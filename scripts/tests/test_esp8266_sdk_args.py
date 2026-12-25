"""Unit tests for scripts/esp8266_sdk_args.py: prototypes pass the SDK every argument it reads."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # scripts/ for `import esp8266_sdk_args`
import esp8266_sdk_args

# ieee80211_node_pwrsave as objdump -d lists it: a3 is read, the power-save state, before any write.
PWRSAVE = (
    "00000008 <ieee80211_node_pwrsave>:\n"
    "   8:\tf0c112      \taddi\ta1, a1, -16\n"
    "   b:\t1109        \ts32i.n\ta0, a1, 4\n"
    "   d:\t0129        \ts32i.n\ta2, a1, 0\n"
    "   f:\t2208        \tl32i.n\ta0, a2, 8\n"
    "  11:\t838c        \tbeqz.n\ta3, 1d <ieee80211_node_pwrsave+0x15>\n"
    "  13:\t031c        \tmovi.n\ta3, 16\n"
    "  29:\t0000c0      \tcallx0\ta0\n"
)
# One argument: a3 and a4 are written before they are read.
DELIVER = (
    "0000000c <deliver>:\n"
    "   c:\tf0c112      \taddi\ta1, a1, -16\n"
    "  11:\t0208        \tl32i.n\ta0, a2, 0\n"
    "  13:\t030c        \tmovi.n\ta3, 0\n"
    "  15:\t203330      \tor\ta4, a3, a3\n"
    "  18:\t0000c0      \tcallx0\ta0\n"
)


def test_a_function_reads_the_registers_it_uses_before_writing() -> None:
    assert esp8266_sdk_args.argument_registers(PWRSAVE + DELIVER) == {"ieee80211_node_pwrsave": 2, "deliver": 1}


def test_the_first_definition_of_a_symbol_counts() -> None:
    later = DELIVER.replace("<deliver>", "<ieee80211_node_pwrsave>")
    assert esp8266_sdk_args.argument_registers(PWRSAVE + later)["ieee80211_node_pwrsave"] == 2


def test_prototypes_count_their_argument_registers() -> None:
    source = (
        "void ieee80211_node_pwrsave(uint8_t* node);\n"
        "void ieee80211_ht_updateparams(uint8_t* vif, const uint8_t* htcap, const uint8_t* htinfo);\n"
        "uint8_t sdkPbufFree(void* p) asm(\"pbuf_free\");\n"
        "int sdkPrintf(const char* format, ...) asm(\"os_printf_plus\");\n"
        "void pm_keep_active_enable();\n"
        "void timer(int id, uint64_t delay);\n"
        "int ets_vsnprintf(char* buf, size_t size, const char* fmt, va_list args);\n"
        "    void indented(int a, int b);\n"
        "bool defined(int a) { return a != 0; }\n"
    )
    assert esp8266_sdk_args.declared_registers(source) == {
        "ieee80211_node_pwrsave": 1,
        "ieee80211_ht_updateparams": 3,
        "pbuf_free": 1,
        "pm_keep_active_enable": 0,
        "timer": 4,  # the 64-bit delay takes the pair a4/a5
        "ets_vsnprintf": 6,  # the va_list fills a5 to a7
    }


def test_a_prototype_short_of_an_argument_is_found() -> None:
    read = esp8266_sdk_args.argument_registers(PWRSAVE)
    short = {"esp8266Net80211Hostap.cpp": "void ieee80211_node_pwrsave(uint8_t* node);\n"}
    whole = {"esp8266Net80211Hostap.cpp": "void ieee80211_node_pwrsave(uint8_t* node, int enable);\n"}
    assert esp8266_sdk_args.offenders(short, read) == [("esp8266Net80211Hostap.cpp", "ieee80211_node_pwrsave", 1, 2)]
    assert esp8266_sdk_args.offenders(whole, read) == []


def test_each_file_is_checked_on_its_own() -> None:
    read = esp8266_sdk_args.argument_registers(PWRSAVE)
    sources = {
        "a.cpp": "void ieee80211_node_pwrsave(uint8_t* node);\n",
        "b.cpp": "void ieee80211_node_pwrsave(uint8_t* node, int enable);\n",
    }
    assert esp8266_sdk_args.offenders(sources, read) == [("a.cpp", "ieee80211_node_pwrsave", 1, 2)]


def test_a_function_the_sdk_lacks_is_not_judged() -> None:
    assert esp8266_sdk_args.offenders({"a.cpp": "void ours(int a);\n"}, {}) == []
