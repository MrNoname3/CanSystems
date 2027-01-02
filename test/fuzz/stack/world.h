#pragma once
// The chip as the Wi-Fi stack sees it, on a PC: registers, boot ROM, heap, tasks, interrupts, time.
#include <stddef.h>
#include <stdint.h>
struct EsfBuf;
void worldBoot();                                  // maps the registers and runs the SDK's boot
void worldSnapshot(int32_t slot);                  // keeps the whole state of the stack
void worldRestore(int32_t slot);                   // goes back to it, every later heap block freed
void worldRun();                                   // tasks and transmits until nothing is left to do
void worldAdvance(uint32_t microseconds);          // time, with its timers
uint32_t worldNow();                               // microseconds
bool worldReceive(const uint8_t* rx, const uint8_t* frame, size_t length, bool sniffed);   // rx: the MAC's 12 bytes before a frame
uint32_t worldFilterBits(const uint8_t* frame, size_t length);
void worldFailAlloc(int32_t nth);                  // the nth allocation from now fails; 0 none
void worldTxResult(uint8_t code, uint8_t count);   // what the next transmits end with
void worldFill(uint8_t value);                   // what memory nobody has written holds from now: heap, pooled frames, the stack
void worldCompare(bool second);                  // keeps the frames sent from now, or, second, holds them against the kept ones
void worldCompareEnd();                          // as many as were kept, or it aborts
void worldPreempt(uint32_t seed);                  // the MAC's interrupts come in the middle of tasks from now; 0: between them
void worldInterruptible(bool on);                  // around a call of the SDK, which they may interrupt as well
size_t worldLiveBlocks();
size_t worldLiveBytes();
void worldListBlocks(size_t since);
extern bool worldVerbose;
void onAir(const uint8_t* frame, size_t length, const EsfBuf* buffer);   // air.cpp: a frame the stack sent
extern "C" uint32_t fuzzRandom();
#define REG(a) (*reinterpret_cast<volatile uint32_t*>(a))
