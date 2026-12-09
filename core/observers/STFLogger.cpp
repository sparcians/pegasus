#include "STFLogger.hpp"
#include "arch/RegisterSet.hpp"
#include "core/PegasusState.hpp"
#include "core/VecElements.hpp"
#include "include/gen/pegasus_version.hpp"
#include "core/PegasusCore.hpp"
#include "system/PegasusSystem.hpp"

namespace pegasus
{
    STFLogger::STFLogger(const uint32_t reg_width, uint64_t inital_pc, const std::string & filename,
                         PegasusState* state, std::optional<uint32_t> opcode_trigger,
                         bool use_trace_points) :
        Observer((reg_width == 32) ? ObserverMode::RV32 : ObserverMode::RV64),
        filename_(filename),
        opcode_trigger_(opcode_trigger),
        use_trace_points_(use_trace_points),
        vector_enabled_(state->isExtensionEnabled("v"))
    {
        if (false == use_trace_points_)
        {
            // Immediate turn on tracing
            startSTFTrace_(inital_pc, filename, state);
        }
        else
        {
            enabled_ = false;
        }
    }

    void STFLogger::startSTFTrace_(uint64_t inital_pc, const std::string & filename,
                                   PegasusState* state)
    {
        enabled_ = true;
        try
        {
            stf_writer_.open(filename);
        }
        catch (std::exception & e)
        {
            std::cerr << "Issues with the STF Filename: " << e.what() << std::endl;
            throw;
        }

        const std::string pegasus_version =
            "Pegasus v" + MAJOR_VERSION + "." + MINOR_VERSION + "." + MINOR_MINOR_VERSION;
        stf_writer_.addTraceInfo(stf::TraceInfoRecord(
            stf::STF_GEN::STF_GEN_PEGASUS, std::stoul(MAJOR_VERSION), std::stoul(MINOR_VERSION),
            std::stoul(MINOR_MINOR_VERSION), pegasus_version));

        if (state->getXlen() == 32)
        {
            stf_writer_.setHeaderIEM(stf::INST_IEM::STF_INST_IEM_RV32);
        }
        else
        {
            stf_writer_.setHeaderIEM(stf::INST_IEM::STF_INST_IEM_RV64);
            stf_writer_.setTraceFeature(stf::TRACE_FEATURES::STF_CONTAIN_RV64);
        }

        // TODO: Add support for PTE
        // stf_writer_.setTraceFeature(stf::TRACE_FEATURES::STF_CONTAIN_PTE);

        const auto & isa = state->getISAString();

        if (vector_enabled_)
        {
            stf_writer_.setVLen(state->getVectorConfig()->getVLEN());
        }
        stf_writer_.setISA(stf::ISA::RISCV);
        stf_writer_.setISAExtendedInfo(isa);
        stf_writer_.setHeaderPC(inital_pc);
        stf_writer_.finalizeHeader();
        if (state->getXlen() == 32)
        {
            recordRegState_<uint32_t>(state);
        }
        else
        {
            recordRegState_<uint64_t>(state);
        }
    }

    template <typename XLEN, typename F>
    void STFLogger::writeInstRegRecord_(PegasusState* state, F get_stf_reg_type)
    {
        for (const auto & src_reg : src_regs_)
        {
            const auto stf_reg_type = get_stf_reg_type(src_reg.reg_id.reg_type);
            if (src_reg.reg_id.reg_type != RegType::VECTOR)
            {
                const bool is_x0 =
                    (src_reg.reg_id.reg_type == RegType::INTEGER) && (src_reg.reg_id.reg_num == 0);
                if (not is_x0)
                {
                    // FP regs are always 8 bytes but int uses XLEN width
                    const uint64_t reg_value = (src_reg.reg_id.reg_type == RegType::FLOATING_POINT)
                                                   ? src_reg.getRegValue<uint64_t>()
                                                   : src_reg.getRegValue<XLEN>();
                    stf_writer_ << stf::InstRegRecord(
                        src_reg.reg_id.reg_num, stf_reg_type,
                        stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE, reg_value);
                }
            }
            else
            {
                stf_writer_ << stf::InstRegRecord(src_reg.reg_id.reg_num, stf_reg_type,
                                                  stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE,
                                                  src_reg.getRegValue<std::vector<uint64_t>>());
            }
        }

        for (const auto & [csr_num, csr_read] : csr_reads_)
        {
            stf_writer_ << stf::InstRegRecord(csr_num, stf::Registers::STF_REG_TYPE::CSR,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE,
                                              csr_read.getRegValue<XLEN>());
        }

        for (const auto & [csr_num, csr_write] : csr_writes_)
        {
            stf_writer_ << stf::InstRegRecord(csr_num, stf::Registers::STF_REG_TYPE::CSR,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_DEST,
                                              csr_write.getNewValue<XLEN>());
        }

        for (const auto & dst_reg : dst_regs_)
        {
            const auto stf_reg_type = get_stf_reg_type(dst_reg.reg_id.reg_type);
            if (dst_reg.reg_id.reg_type != RegType::VECTOR)
            {
                stf_writer_ << stf::InstRegRecord(dst_reg.reg_id.reg_num, stf_reg_type,
                                                  stf::Registers::STF_REG_OPERAND_TYPE::REG_DEST,
                                                  dst_reg.getNewValue<uint64_t>());
            }
            else
            {
                stf_writer_ << stf::InstRegRecord(dst_reg.reg_id.reg_num, stf_reg_type,
                                                  stf::Registers::STF_REG_OPERAND_TYPE::REG_DEST,
                                                  dst_reg.getNewValue<std::vector<uint64_t>>());
            }
        }

        if (state->getCurrentInst()->getMavisOpcodeInfo()->isInstType(
                mavis::OpcodeInfo::InstructionTypes::VECTOR))
        {
            if (state->getCurrentInst()->isVectorInstMasked())
            {
                stf_writer_ << stf::InstRegRecord(
                    pegasus::V0, stf::Registers::STF_REG_TYPE::VECTOR,
                    stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE,
                    readVectorRegister_(state, RegId{RegType::VECTOR, pegasus::V0, "V0"}));
            }

            stf_writer_ << stf::InstRegRecord(VL, stf::Registers::STF_REG_TYPE::CSR,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE,
                                              READ_CSR_REG<XLEN>(state, VL));

            stf_writer_ << stf::InstRegRecord(VTYPE, stf::Registers::STF_REG_TYPE::CSR,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_SOURCE,
                                              READ_CSR_REG<XLEN>(state, VTYPE));
        }
    }

    template <typename XLEN> void STFLogger::writeEventRecord_(PegasusState* state)
    {
        stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::MODE_CHANGE,
                                        static_cast<uint32_t>(state->getPrivMode()));

        if (fault_cause_.isValid())
        {
            switch (fault_cause_.getValue())
            {
                case FaultCause::INST_ADDR_MISALIGNED:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::INST_ADDR_MISALIGN,
                        static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)));
                    break;

                case FaultCause::INST_ACCESS:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::INST_ADDR_FAULT,
                        static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)));
                    break;

                case FaultCause::INST_PAGE_FAULT:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::INST_PAGE_FAULT,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen())});
                    break;

                case FaultCause::LOAD_ADDR_MISALIGNED:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::LOAD_ADDR_MISALIGN,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::LOAD_ACCESS:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::LOAD_ACCESS_FAULT,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::STORE_AMO_ADDR_MISALIGNED:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::STORE_ADDR_MISALIGN,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::STORE_AMO_ACCESS:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::STORE_ACCESS_FAULT,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::LOAD_PAGE_FAULT:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::LOAD_PAGE_FAULT,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::STORE_AMO_PAGE_FAULT:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::STORE_PAGE_FAULT,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(state->getXlen()),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL))});
                    break;

                case FaultCause::ILLEGAL_INST:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::ILLEGAL_INST,
                        {static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)),
                         static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MTVAL)),
                         static_cast<XLEN>(state->getXlen())});
                    break;

                case FaultCause::BREAKPOINT:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::BREAKPOINT,
                        static_cast<XLEN>(READ_CSR_REG<XLEN>(state, MEPC)));
                    break;

                case FaultCause::USER_ECALL:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::USER_ECALL,
                        static_cast<XLEN>(READ_INT_REG<XLEN>(state, 17)));
                    break;

                case FaultCause::SUPERVISOR_ECALL:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::SUPERVISOR_ECALL,
                        static_cast<XLEN>(READ_INT_REG<XLEN>(state, 17)));
                    break;

                case FaultCause::MACHINE_ECALL:
                    stf_writer_ << stf::EventRecord(
                        stf::EventRecord::TYPE::MACHINE_ECALL,
                        static_cast<XLEN>(READ_INT_REG<XLEN>(state, 17)));
                    break;

                default:
                    sparta_assert(false, "STFLogger: Unknown fault cause");
            }
        }
        else if (interrupt_cause_.isValid())
        {
            switch (interrupt_cause_.getValue())
            {
                case InterruptCause::SUPERVISOR_SOFTWARE:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_SUPERVISOR_SOFTWARE,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::MACHINE_SOFTWARE:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_MACHINE_SOFTWARE,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::SUPERVISOR_TIMER:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_SUPERVISOR_TIMER,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::MACHINE_TIMER:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_MACHINE_TIMER,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::SUPERVISOR_EXTERNAL:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_USER_EXT,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::MACHINE_EXTERNAL:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_MACHINE_EXT,
                                                    {static_cast<XLEN>(0)});
                    break;

                case InterruptCause::COUNTER_OVERFLOW:
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::INT_USER_SOFTWARE,
                                                    {static_cast<XLEN>(0)});
                    break;

                default:
                    sparta_assert(false, "STFLogger: Unknown interrupt");
            }
        }

        stf_writer_ << stf::EventPCTargetRecord(
            static_cast<uint64_t>(READ_CSR_REG<XLEN>(state, MTVEC)));
    }

    std::string STFLogger::genTraceName_()
    {
        // Find the position of the .zstf or .stf
        const size_t dotPos = filename_.find_last_of('.');
        return filename_.substr(0, dotPos) + current_symbol_ + "_"
               + std::to_string(++trace_instance_) + filename_.substr(dotPos);
    }

    void STFLogger::enableObserver_(PegasusState* state)
    {
        const PegasusInstPtr & inst = state->getCurrentInst();
        if (inst)
        {
            if (enabled_ == false)
            {
                // See if we should enable tracing
                sparta_assert(
                    use_trace_points_,
                    "Somehow the STF logger was not enabled, but trace points aren't used? "
                        << "How do we turn on the STF logger?");
                if (inst->getOpcode() == STF_START_TRACE)
                {
                    startSTFTrace_(state->getNextPc(), genTraceName_(), state);
                    enabled_ = true;
                }
            }
        }
    }

    void STFLogger::disableObserver_(PegasusState* state)
    {
        const PegasusInstPtr & inst = state->getCurrentInst();
        if (inst)
        {
            if (enabled_ && use_trace_points_)
            {
                if (inst->getOpcode() == STF_STOP_TRACE)
                {
                    stf_writer_.close();
                    enabled_ = false;
                }
            }
        }
    }

    void STFLogger::postExecute_(PegasusState* state)
    {
        for (const auto & mem_write : mem_writes_)
        {
            stf_writer_ << stf::InstMemAccessRecord(mem_write.paddr, mem_write.size, 0,
                                                    stf::INST_MEM_ACCESS::WRITE);
            stf_writer_ << stf::InstMemContentRecord(mem_write.mem_value.getValue<uint64_t>());
        }

        for (const auto & mem_read : mem_reads_)
        {
            stf_writer_ << stf::InstMemAccessRecord(mem_read.paddr, mem_read.size, 0,
                                                    stf::INST_MEM_ACCESS::READ);
            stf_writer_ << stf::InstMemContentRecord(mem_read.mem_value.getValue<uint64_t>());
        }

        auto get_stf_reg_type = [](const RegType reg_type)
        {
            switch (reg_type)
            {
                case RegType::INTEGER:
                    return stf::Registers::STF_REG_TYPE::INTEGER;

                case RegType::FLOATING_POINT:
                    return stf::Registers::STF_REG_TYPE::FLOATING_POINT;

                case RegType::VECTOR:
                    return stf::Registers::STF_REG_TYPE::VECTOR;

                case RegType::CSR:
                    return stf::Registers::STF_REG_TYPE::CSR;

                default:
                    sparta_assert(false, "Invalid register type!");
                    // Added a dummy return to satisfy compiler (unreachable)
                    return stf::Registers::STF_REG_TYPE::INTEGER;
            }
        };

        uint32_t opcode = 0;
        uint32_t opcode_size = 4;

        if (state->getCurrentInst() != nullptr)
        {
            const auto & current_inst = *state->getCurrentInst();
            opcode = current_inst.getOpcode();
            opcode_size = current_inst.getOpcodeSize();
        }
        else
        {
            opcode = state->getSimState()->current_opcode;
        }

        if (state->getCurrentInst() != nullptr)
        {
            const auto & current_inst = *state->getCurrentInst();
            if (state->getXlen() == 32)
            {
                writeInstRegRecord_<uint32_t>(state, get_stf_reg_type);
            }
            else
            {
                writeInstRegRecord_<uint64_t>(state, get_stf_reg_type);
            }

            if (current_inst.isChangeOfFlowInst())
            {
                if (current_inst.isReturnInst())
                {
                    stf_writer_ << stf::EventRecord(stf::EventRecord::TYPE::MODE_CHANGE,
                                                    static_cast<uint32_t>(state->getPrivMode()));
                    stf_writer_ << stf::EventPCTargetRecord(state->getNextPc());
                }
                // Do not insert a PC target if the branch is not taken
                else if (state->isBranchTaken())
                {
                    // Taken branch
                    stf_writer_ << stf::InstPCTargetRecord(state->getNextPc());
                }

                // Get the name of function we're now in
                const auto symbols =
                    state->getCore()->getSystem()->findSymbol(state->getNextPc(), true);
                if (symbols)
                {
                    std::ostringstream func_name;
                    for (const auto & symbol : symbols.value())
                    {
                        func_name << "_" << symbol.name;
                    }
                    current_symbol_ = func_name.str();
                }
            }
        }

        if (fault_cause_.isValid() || interrupt_cause_.isValid())
        {
            if (state->getXlen() == 32)
            {
                writeEventRecord_<uint32_t>(state);
            }
            else
            {
                writeEventRecord_<uint64_t>(state);
            }
        }

        if (opcode_size == 2)
        {
            stf_writer_ << stf::InstOpcode16Record(opcode);
        }
        else
        {
            stf_writer_ << stf::InstOpcode32Record(opcode);
        }

        if (opcode_trigger_ && (opcode_trigger_.value() == opcode))
        {
            // Close current trace, open a new one
            stf_writer_.close();

            startSTFTrace_(state->getNextPc(), genTraceName_(), state);
        }
    }

    template <typename Var, typename... Val> constexpr bool isOneOf(Var && var, Val &&... val)
    {
        return ((var == val) || ...);
    }

    template <typename XLEN> void STFLogger::recordRegState_(PegasusState* state)
    {
        // Recording int registers
        for (uint64_t i = 0; i < 32; ++i)
        {
            stf_writer_ << stf::InstRegRecord(i, stf::Registers::STF_REG_TYPE::INTEGER,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_STATE,
                                              READ_INT_REG<XLEN>(state, i));
        }
        // Recording fp registers
        for (uint64_t i = 0; i < state->getFpRegisterSet()->getNumRegisters(); ++i)
        {
            stf_writer_ << stf::InstRegRecord(i, stf::Registers::STF_REG_TYPE::FLOATING_POINT,
                                              stf::Registers::STF_REG_OPERAND_TYPE::REG_STATE,
                                              READ_FP_REG<XLEN>(state, i));
        }

        if (vector_enabled_)
        {
            // Recording vector registers
            for (uint32_t i = 0; i < state->getVecRegisterSet()->getNumRegisters(); ++i)
            {
                stf_writer_ << stf::InstRegRecord(
                    i, stf::Registers::STF_REG_TYPE::VECTOR,
                    stf::Registers::STF_REG_OPERAND_TYPE::REG_STATE,
                    readVectorRegister_(state, RegId{RegType::VECTOR, i, "V" + std::to_string(i)}));
            }
        }

        // Recording csr Registers
        auto csr_rset = state->getCsrRegisterSet();
        for (size_t i = 0; i < csr_rset->getNumRegisters(); ++i)
        {
            if (false == vector_enabled_ and isOneOf(i, VL, VTYPE, VLENB))
            {
                continue;
            }

            if (auto reg = csr_rset->getRegister(i))
            {
                stf_writer_ << stf::InstRegRecord(i, stf::Registers::STF_REG_TYPE::CSR,
                                                  stf::Registers::STF_REG_OPERAND_TYPE::REG_STATE,
                                                  reg->dmiRead<XLEN>());
            }
        }
    }
} // namespace pegasus
