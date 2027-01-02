// The first object of the stack's in the link order: its code, data and .bss begin at these.
extern "C" {
alignas(64) char stackDataFirst[64] = { 1 };
alignas(64) char stackBssFirst[64];
void stackTextFirst() {}
}
