#include "core/observers/CoSimObserver.hpp"
#include "core/PegasusCore.hpp"
#include "core/PegasusInst.hpp"
#include "cosim/CoSimEventPipeline.hpp"
#include "cosim/PegasusCoSim.hpp"
#include "include/PegasusUtils.hpp"
#include "include/PegasusTranslateTypes.hpp"
#include "system/PegasusSystem.hpp"
#include "simdb/pipeline/Pipeline.hpp"
#include "sparta/serialization/checkpoint/CherryPickFastCheckpointer.hpp"
#include "softfloat.h"

namespace pegasus::cosim
{
    CoSimObserver::CoSimObserver(sparta::log::MessageSource & cosim_logger,
                                 CoSimEventPipeline* evt_pipeline, CoSimCheckpointer* checkpointer,
                                 CoreId core_id, HartId hart_id) :
        Observer(ObserverMode::RV64),
        cosim_logger_(cosim_logger),
        evt_pipeline_(evt_pipeline),
        checkpointer_(checkpointer),
        core_id_(core_id),
        hart_id_(hart_id)
    {
        // TODO: CoSimObserver for rv32
    }

    CoSimEventPipeline* CoSimObserver::getEventPipeline() { return evt_pipeline_; }

    const CoSimEventPipeline* CoSimObserver::getEventPipeline() const { return evt_pipeline_; }

    CoSimCheckpointer* CoSimObserver::getCheckpointer() { return checkpointer_; }

    const CoSimCheckpointer* CoSimObserver::getCheckpointer() const { return checkpointer_; }

    void CoSimObserver::preExecute_(PegasusState* state) { resetLastEvent_(state); }

    void CoSimObserver::postExecute_(PegasusState* state)
    {
        auto & last_event = last_event_.getValue();
        for (auto & src_reg : src_regs_)
        {
            last_event.register_reads_.emplace_back(src_reg.reg_id,
                                                    src_reg.getObservedValue().getByteVector());
        }

        for (auto & dst_reg : dst_regs_)
        {
            last_event.register_writes_.emplace_back(dst_reg.reg_id,
                                                     dst_reg.getObservedNewValue().getByteVector(),
                                                     dst_reg.getObservedValue().getByteVector());
        }

        // Capture the implicit csr reads alongside the csr_writes_
        for (auto & [csr_num, csr_read] : csr_reads_)
        {
            (void)csr_num;
            last_event.register_reads_.emplace_back(csr_read.reg_id,
                                                    csr_read.getObservedValue().getByteVector());
        }

        for (auto & [csr_num, csr_write] : csr_writes_)
        {
            (void)csr_num;
            last_event.register_writes_.emplace_back(
                csr_write.reg_id, csr_write.getObservedNewValue().getByteVector(),
                csr_write.getObservedValue().getByteVector());
        }

        for (auto & mem_read : mem_reads_)
        {
            last_event.memory_reads_.emplace_back(mem_read.source, mem_read.paddr, mem_read.vaddr,
                                                  mem_read.size,
                                                  mem_read.mem_value.getByteVector());
        }

        if (last_event.opcode_ == ECALL_OPCODE)
        {
            const uint64_t x10_value = state->getXlen() == 64 ? READ_INT_REG<RV64>(state, 10)
                                                              : READ_INT_REG<RV32>(state, 10);
            last_event.ecall_x10_changes_.postExecute(x10_value);
        }

        for (auto & mem_write : mem_writes_)
        {
            last_event.memory_writes_.emplace_back(
                mem_write.source, mem_write.paddr, mem_write.vaddr, mem_write.size,
                mem_write.mem_value.getByteVector(), mem_write.mem_prev_value.getByteVector());
        }

        last_event.done_ = true;
        last_event.sim_state_current_uid_ = state->getSimState()->current_uid;

        if (const auto & reservation = state->getCore()->getReservation(state->getHartId());
            reservation.isValid())
        {
            last_event.end_reservation_ = reservation;
        }

        last_event.end_softfloat_flags_.softfloat_roundingMode = softfloat_roundingMode;
        last_event.end_softfloat_flags_.softfloat_detectTininess = softfloat_detectTininess;
        last_event.end_softfloat_flags_.softfloat_exceptionFlags = softfloat_exceptionFlags;
        last_event.end_softfloat_flags_.extF80_roundingPrecision = extF80_roundingPrecision;

        last_event.next_pc_ = state->getPc();
        last_event.next_priv_ = state->getPrivMode();

        using TStage = pegasus::translate_types::TranslationStage;
        auto s_priv_mode = state->getLdstPrivMode(TStage::SUPERVISOR);
        auto v_priv_mode = state->getLdstPrivMode(TStage::VIRTUAL_SUPERVISOR);
        auto g_priv_mode = state->getLdstPrivMode(TStage::GUEST);
        last_event.next_ldst_priv_[static_cast<uint32_t>(TStage::SUPERVISOR)] = s_priv_mode;
        last_event.next_ldst_priv_[static_cast<uint32_t>(TStage::VIRTUAL_SUPERVISOR)] = v_priv_mode;
        last_event.next_ldst_priv_[static_cast<uint32_t>(TStage::GUEST)] = g_priv_mode;

        last_event.excp_code_ = state->getCurrentException();
        sparta_assert(
            last_event.next_pc_ != last_event.curr_pc_,
            "Next PC is the same as the current PC! Check ordering of post-execute Events");

        setChangeOfFlow_(state);

        sendLastEvent_(state);
    }

    /**
    The callback for preException happens in the following order:

    - state->throwException(cause) we save the cause and then `throw ActionException`.
    - ActionException is caught by the running ActionGroup
    - This triggers, `PegasusState::preException_`, which does the callback for
    `Observer::preException`

     */
    void CoSimObserver::preException_(PegasusState* state)
    {
        resetLastEvent_(state);

        // Here the base Observer has captured the exception/fault already now we need to handle it
        // through the CoSimObserver::preException_

        auto & last_event = last_event_.getValue();
        if (interrupt_cause_
                .isValid()) // If we get an interrupt (TODO: Write code to raise interrupts - they
                            // are not being raised in pegasus right now)
        {
            last_event.type_ = Event::Type::INTERRUPT;
            last_event.excp_type_ = ExcpType::INTERRUPT;
        }
        else if (fault_cause_.isValid()) // If we get a fault
        {
            switch (fault_cause_.getValue())
            {
                case FaultCause::USER_ECALL:
                case FaultCause::SUPERVISOR_ECALL:
                case FaultCause::VIRTUAL_SUPERVISOR_ECALL:
                case FaultCause::MACHINE_ECALL:
                    last_event.excp_type_ = ExcpType::SYSTEM_CALL;
                    break;
                default:
                    last_event.excp_type_ = ExcpType::FAULT;
                    break;
            }
        }
    }

    InstType CoSimObserver::determineInstType_(const PegasusInstPtr & inst)
    {
        using ITypes = mavis::OpcodeInfo::InstructionTypes;
        const auto & opcode_info = inst->getMavisOpcodeInfo();

        if (opcode_info->isInstType(ITypes::VECTOR))
        {
            return InstType::VECTOR;
        }
        if ((opcode_info->isInstTypeAnyOf(ITypes::BRANCH, ITypes::JAL, ITypes::JALR)
             || inst->isChangeOfFlowInst())
            && !inst->isReturnInst())
        {
            return InstType::BRANCH;
        }
        if (opcode_info->isInstTypeAllOf(ITypes::STORE, ITypes::ATOMIC)
            && !opcode_info->isInstType(ITypes::LOAD))
        {
            return InstType::STORECOND;
        }
        if (opcode_info->isInstType(ITypes::STORE))
        {
            return InstType::STORE;
        }
        if (opcode_info->isInstType(ITypes::LOAD))
        {
            return InstType::LOAD;
        }
        if (opcode_info->isInstTypeAnyOf(ITypes::SYSTEM, ITypes::CSR, ITypes::FENCE))
        {
            return InstType::MISC;
        }
        if (opcode_info->isInstType(ITypes::FLOAT))
        {
            return InstType::FLOATING_POINT;
        }
        if (opcode_info->isInstType(ITypes::INT))
        {
            return InstType::SCALAR;
        }
        return InstType::MISC;
    }

    void CoSimObserver::setChangeOfFlow_(PegasusState* state)
    {
        auto & last_event = last_event_.getValue();

        const bool trapped = fault_cause_.isValid() || interrupt_cause_.isValid();
        const bool has_opcode_size =
            last_event.opcode_size_ != std::numeric_limits<OpcodeSize>::max();
        const uint64_t xlen_mask =
            (state->getXlen() == 64) ? std::numeric_limits<uint64_t>::max() : 0xffffffffull;
        const Addr fall_through_pc =
            has_opcode_size ? ((last_event.curr_pc_ + last_event.opcode_size_) & xlen_mask)
                            : std::numeric_limits<Addr>::max();

        if (trapped)
        {
            // The trap redirected the PC. Without the trap, execution would have continued to the
            // next instruction
            last_event.is_change_of_flow_ = true;
            last_event.alternate_next_pc_ = fall_through_pc;
            return;
        }

        const bool is_branch = (last_event.inst_type_ == InstType::BRANCH);
        last_event.is_change_of_flow_ =
            (has_opcode_size && (last_event.next_pc_ != fall_through_pc))
            || (is_branch && state->isBranchTaken());

        const auto & inst = state->getCurrentInst();
        if (inst && is_branch
            && inst->getMavisOpcodeInfo()->isInstType(
                mavis::OpcodeInfo::InstructionTypes::CONDITIONAL))
        {
            last_event.alternate_next_pc_ =
                last_event.is_change_of_flow_
                    ? fall_through_pc
                    : ((last_event.curr_pc_ + inst->getImmediate()) & xlen_mask);
        }
    }

    void CoSimObserver::resetLastEvent_(PegasusState* state)
    {
        last_event_ = cosim::Event(cosim::Event::Type::INSTRUCTION);
        auto & last_event = last_event_.getValue();
        last_event.core_id_ = core_id_;
        last_event.hart_id_ = hart_id_;

        if (auto inst = state->getCurrentInst())
        {
            last_event.arch_id_ = inst->getUid();
            last_event.opcode_ = inst->getOpcode();
            last_event.opcode_size_ = inst->getOpcodeSize();
            last_event.dasm_string_ = inst->getMavisOpcodeInfo()->dasmString();
            if (last_event.opcode_ == ECALL_OPCODE)
            {
                const uint64_t curr_x10 = state->getXlen() == 64 ? READ_INT_REG<RV64>(state, 10)
                                                                 : READ_INT_REG<RV32>(state, 10);
                last_event.ecall_x10_changes_.preExecute(curr_x10);
            }
            last_event.inst_type_ = determineInstType_(inst);
        }
        else
        {
            // No instruction means the fetch unit was not able to decode
            // the current opcode. Set the opcode from the SimState instead.
            last_event.opcode_ = state->getSimState()->current_opcode;
        }

        last_event.curr_pc_ = state->getPc();
        last_event.curr_priv_ = state->getPrivMode();

        using TStage = pegasus::translate_types::TranslationStage;
        auto s_priv_mode = state->getLdstPrivMode(TStage::SUPERVISOR);
        auto v_priv_mode = state->getLdstPrivMode(TStage::VIRTUAL_SUPERVISOR);
        auto g_priv_mode = state->getLdstPrivMode(TStage::GUEST);
        last_event.curr_ldst_priv_[static_cast<uint32_t>(TStage::SUPERVISOR)] = s_priv_mode;
        last_event.curr_ldst_priv_[static_cast<uint32_t>(TStage::VIRTUAL_SUPERVISOR)] = v_priv_mode;
        last_event.curr_ldst_priv_[static_cast<uint32_t>(TStage::GUEST)] = g_priv_mode;

        last_event.prev_excp_code_ = state->getCurrentException();

        if (const auto & reservation = state->getCore()->getReservation(state->getHartId());
            reservation.isValid())
        {
            last_event.start_reservation_ = reservation;
        }

        last_event.start_softfloat_flags_.softfloat_roundingMode = softfloat_roundingMode;
        last_event.start_softfloat_flags_.softfloat_detectTininess = softfloat_detectTininess;
        last_event.start_softfloat_flags_.softfloat_exceptionFlags = softfloat_exceptionFlags;
        last_event.start_softfloat_flags_.extF80_roundingPrecision = extF80_roundingPrecision;

        const auto & inst = state->getCurrentInst();
        if (inst && inst->hasCsr())
        {
            const uint32_t csr =
                inst->getMavisOpcodeInfo()->getSpecialField(mavis::OpcodeInfo::SpecialField::CSR);
            if (state->getCsrRegisterSet()->getRegister(csr))
            {
                last_event.inst_csr_ = csr;
            }
        }
    }

    void CoSimObserver::sendLastEvent_(PegasusState* state)
    {
        auto & last_event = last_event_.getValue();
        sparta_assert(last_event.isDone(), "Last Event is not done yet!");
        last_event.event_uid_ = checkpointer_->getFastCheckpointer().createCheckpoint();

        COSIMLOG(last_event);
        if (last_event.getRegisterReads().empty() == false)
        {
            COSIMLOG("    " << last_event.getRegisterReads());
        }
        if (last_event.getRegisterWrites().empty() == false)
        {
            COSIMLOG("    " << last_event.getRegisterWrites());
        }
        if (last_event.getMemoryReads().empty() == false)
        {
            COSIMLOG("    " << last_event.getMemoryReads());
        }
        if (last_event.getMemoryWrites().empty() == false)
        {
            COSIMLOG("    " << last_event.getMemoryWrites());
        }

        auto sim_stopped = state->getSimState()->sim_stopped;
        evt_pipeline_->onStep(std::move(last_event));
        if (sim_stopped)
        {
            stopSim();
        }
        last_event_.clearValid();
    }

    void CoSimObserver::stopSim() { evt_pipeline_->stopSim(); }

} // namespace pegasus::cosim
