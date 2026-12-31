#pragma once

#include "cosim/Event.hpp"

#include <memory>
#include <string>
#include <vector>

namespace pegasus::cosim
{
    /*!
     * \class EventBuilder
     *
     * \brief Builds an Event outside of Pegasus
     *
     * Event's fields can only be set by Pegasus's own classes. EventBuilder lets another model
     * (e.g. another functional model or RTL) describe what it executed as a cosim Event, so the
     * same Event can be compared against Pegasus's and returned through the CoSim API with an
     * EventAccessor:
     *
     * \code
     *   auto event = EventBuilder(euid, core_id, hart_id)
     *                    .setPc(pc, next_pc)
     *                    .setOpcode(opcode, 4)
     *                    .addRegisterWrite({RegType::INTEGER, 5, "x5"}, value, prev_value)
     *                    .build();
     *   return EventAccessor(event);
     * \endcode
     *
     * Fields that are not set keep the same defaults as in a default-constructed Event (e.g. no
     * opcode, no exception). Fields that only make sense inside Pegasus (simulation state UID,
     * region of interest, architectural ID, SoftFloat state, ecall x10 changes, extension
     * changes) cannot be set. checkEventMembers_() lists every Event member and what sets it.
     */
    class EventBuilder
    {
      public:
        EventBuilder(uint64_t euid, CoreId core_id, HartId hart_id,
                     Event::Type type = Event::Type::INSTRUCTION) :
            event_(type)
        {
            event_.event_uid_ = euid;
            event_.core_id_ = core_id;
            event_.hart_id_ = hart_id;
        }

        /// PC of the instruction and the PC after it executed (including after a trap)
        EventBuilder & setPc(Addr pc, Addr next_pc)
        {
            event_.curr_pc_ = pc;
            event_.next_pc_ = next_pc;
            return *this;
        }

        /// Whether the event changed the flow of the program (e.g. a taken branch or a trap) and
        /// the next PC if it had not
        EventBuilder & setChangeOfFlow(bool is_change_of_flow, Addr alternate_next_pc)
        {
            event_.is_change_of_flow_ = is_change_of_flow;
            event_.alternate_next_pc_ = alternate_next_pc;
            return *this;
        }

        EventBuilder & setOpcode(Opcode opcode, OpcodeSize opcode_size)
        {
            event_.opcode_ = opcode;
            event_.opcode_size_ = opcode_size;
            return *this;
        }

        EventBuilder & setInstType(InstType inst_type)
        {
            event_.inst_type_ = inst_type;
            return *this;
        }

        EventBuilder & setDisassembly(const std::string & dasm)
        {
            event_.dasm_string_ = dasm;
            return *this;
        }

        /// Privilege mode before and after the event
        EventBuilder & setPrivilegeMode(PrivMode priv, PrivMode next_priv)
        {
            event_.curr_priv_ = priv;
            event_.next_priv_ = next_priv;
            return *this;
        }

        /// Load/store privilege mode before and after the event, for one translation stage
        EventBuilder & setLdStPrivilegeMode(translate_types::TranslationStage stage, PrivMode priv,
                                            PrivMode next_priv)
        {
            event_.curr_ldst_priv_.at(static_cast<uint32_t>(stage)) = priv;
            event_.next_ldst_priv_.at(static_cast<uint32_t>(stage)) = next_priv;
            return *this;
        }

        /// The trap (exception or interrupt) the event took
        EventBuilder & setException(ExcpType excp_type, ExcpCode excp_code)
        {
            event_.excp_type_ = excp_type;
            event_.excp_code_ = excp_code;
            return *this;
        }

        /// The exception code before the event
        EventBuilder & setPrevExceptionCode(ExcpCode excp_code)
        {
            event_.prev_excp_code_ = excp_code;
            return *this;
        }

        /// The CSR accessed by the instruction
        EventBuilder & setCsr(uint32_t csr)
        {
            event_.inst_csr_ = csr;
            return *this;
        }

        EventBuilder & addRegisterRead(const RegId & reg_id, uint64_t value)
        {
            event_.register_reads_.emplace_back(reg_id, value);
            return *this;
        }

        EventBuilder & addRegisterRead(const RegId & reg_id, const std::vector<uint8_t> & value)
        {
            event_.register_reads_.emplace_back(reg_id, value);
            return *this;
        }

        EventBuilder & addRegisterWrite(const RegId & reg_id, uint64_t value, uint64_t prev_value)
        {
            event_.register_writes_.emplace_back(reg_id, value, prev_value);
            return *this;
        }

        EventBuilder & addRegisterWrite(const RegId & reg_id, const std::vector<uint8_t> & value,
                                        const std::vector<uint8_t> & prev_value)
        {
            event_.register_writes_.emplace_back(reg_id, value, prev_value);
            return *this;
        }

        /// Memory read of size bytes; value holds the bytes read (little endian)
        EventBuilder & addMemoryRead(MemAccessSource source, Addr paddr, Addr vaddr, size_t size,
                                     const std::vector<uint8_t> & value)
        {
            event_.memory_reads_.emplace_back(source, paddr, vaddr, size, value);
            return *this;
        }

        /// Memory read of at most 8 bytes
        EventBuilder & addMemoryRead(MemAccessSource source, Addr paddr, Addr vaddr, size_t size,
                                     uint64_t value)
        {
            return addMemoryRead(source, paddr, vaddr, size, convertToByteVector(value, size));
        }

        /// Memory write of size bytes; value and prev_value hold the bytes written and the bytes
        /// they replaced (little endian; prev_value may be empty if not known)
        EventBuilder & addMemoryWrite(MemAccessSource source, Addr paddr, Addr vaddr, size_t size,
                                      const std::vector<uint8_t> & value,
                                      const std::vector<uint8_t> & prev_value = {})
        {
            event_.memory_writes_.emplace_back(source, paddr, vaddr, size, value, prev_value);
            return *this;
        }

        /// Memory write of at most 8 bytes
        EventBuilder & addMemoryWrite(MemAccessSource source, Addr paddr, Addr vaddr, size_t size,
                                      uint64_t value)
        {
            return addMemoryWrite(source, paddr, vaddr, size, convertToByteVector(value, size));
        }

        /// LR/SC reservation address before and after the event
        EventBuilder & setStartReservation(Addr addr)
        {
            event_.start_reservation_ = addr;
            return *this;
        }

        EventBuilder & setEndReservation(Addr addr)
        {
            event_.end_reservation_ = addr;
            return *this;
        }

        /// Marks the event as the last one of the workload
        EventBuilder & setWorkloadExitCode(int exit_code)
        {
            event_.workload_exit_code_ = exit_code;
            return *this;
        }

        /// The finished (done) event. The builder can keep being used, e.g. to build similar
        /// events.
        std::shared_ptr<const Event> build() const
        {
            auto event = std::make_shared<Event>(event_);
            event->done_ = true;
            return event;
        }

      private:
        /*!
         * Fails to compile when a data member is added to or removed from Event: a structured
         * binding must name every member. When it fails, decide whether EventBuilder needs a
         * setter for the new member (and a test in EventBuilder_test.cpp), then update this list.
         * The names follow Event's declaration order, and each comment says what sets the
         * member, or "Pegasus only" for members other models cannot set.
         *
         * Never called: the check happens when the header is compiled.
         */
        static void checkEventMembers_(Event & event)
        {
            [[maybe_unused]] auto & [event_uid,                      // constructor
                                     sim_state_current_uid,          // Pegasus only
                                     type,                           // constructor
                                     core_id,                        // constructor
                                     hart_id,                        // constructor
                                     done,                           // build()
                                     workload_exit_code,             // setWorkloadExitCode()
                                     is_in_region_of_interest,       // Pegasus only
                                     is_entering_region_of_interest, // Pegasus only
                                     is_exiting_region_of_interest,  // Pegasus only
                                     arch_id,                        // Pegasus only
                                     opcode,                         // setOpcode()
                                     opcode_size,                    // setOpcode()
                                     inst_type,                      // setInstType()
                                     is_change_of_flow,              // setChangeOfFlow()
                                     curr_pc,                        // setPc()
                                     next_pc,                        // setPc()
                                     alternate_next_pc,              // setChangeOfFlow()
                                     curr_priv,                      // setPrivilegeMode()
                                     next_priv,                      // setPrivilegeMode()
                                     curr_ldst_priv,                 // setLdStPrivilegeMode()
                                     next_ldst_priv,                 // setLdStPrivilegeMode()
                                     excp_type,                      // setException()
                                     excp_code,                      // setException()
                                     prev_excp_code,                 // setPrevExceptionCode()
                                     inst_csr,                       // setCsr()
                                     start_reservation,              // setStartReservation()
                                     end_reservation,                // setEndReservation()
                                     start_softfloat_flags,          // Pegasus only
                                     end_softfloat_flags,            // Pegasus only
                                     register_reads,                 // addRegisterRead()
                                     register_writes,                // addRegisterWrite()
                                     memory_reads,                   // addMemoryRead()
                                     memory_writes,                  // addMemoryWrite()
                                     ecall_x10_changes,              // Pegasus only
                                     extension_changes,              // Pegasus only
                                     dasm_string                     // setDisassembly()
            ] = event;
        }

        Event event_;
    };
} // namespace pegasus::cosim
