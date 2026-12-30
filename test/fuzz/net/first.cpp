// The first object of lwIP's in the link order: its data and .bss begin at these.
extern "C" {
alignas(64) char netDataFirst[64] = { 1 };
alignas(64) char netBssFirst[64];
}
