#pragma once
#include <signal.h>                                                 /// sigaction(), the trap after each instruction.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <ucontext.h>                                               /// The interrupted registers.

/// @brief Runs an interrupt handler between two machine instructions of the code under test.
/// @details The processor's trap flag stops the code after every instruction; at the chosen one the
/// handler is called on top of it, as a real interrupt would be. Asked for every position in turn,
/// this tries all the places an interrupt can arrive at. An interrupt that falls between
/// noInterrupts() and interrupts() waits for the second one.
namespace InterruptAt {
  inline uint64_t remaining = 0U;
  inline uint64_t executed = 0U;
  inline bool pending = false;
  inline void (*handler)() = nullptr;
  inline bool (*masked)() = nullptr;

#if defined(__x86_64__) && defined(__linux__)
  inline constexpr bool isSupported = true;

  inline void onTrap(int /*signal*/, siginfo_t* /*info*/, void* context) {
    executed++;
    if(pending) {
      if(remaining != 0U) { remaining--; }
      if((remaining == 0U) && !masked()) {
        pending = false;
        handler();
      }
    }
    (void)context;
  }

  inline void setTrapFlag(bool on) {
    if(on) {
      __asm__ volatile("subq $128, %%rsp\n pushfq\n orq $0x100, (%%rsp)\n popfq\n addq $128, %%rsp\n" ::: "cc", "memory");
    } else {
      __asm__ volatile("subq $128, %%rsp\n pushfq\n andq $-257, (%%rsp)\n popfq\n addq $128, %%rsp\n" ::: "cc", "memory");
    }
  }
#else
  inline constexpr bool isSupported = false;
#endif

  /// @brief Runs `body` with `isr` called after its `position`th instruction.
  /// @param isMasked Whether interrupts are off at the moment.
  /// @return Instructions the body took; a position past the end never fired.
  template<typename Body>
  uint64_t run(uint64_t position, void (*isr)(), bool (*isMasked)(), Body&& body) {
    remaining = position;
    executed = 0U;
    handler = isr;
    masked = isMasked;
    pending = true;
#if defined(__x86_64__) && defined(__linux__)
    struct sigaction action{};
    struct sigaction before{};
    action.sa_sigaction = onTrap;
    action.sa_flags = SA_SIGINFO;
    (void)sigaction(SIGTRAP, &action, &before);
    setTrapFlag(true);
    body();
    setTrapFlag(false);
    (void)sigaction(SIGTRAP, &before, nullptr);
#else
    body();
#endif
    pending = false;
    return executed;
  }
}  // namespace InterruptAt
