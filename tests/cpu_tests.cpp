#include "cpu_context.h"
#include "memory.h"
#include "recomp_runtime.h"
#include "audio_mixer.h"
#include "disc_fs.h"
#include "mc_hle.h"
#include "input.h"
#include "app_config.h"
#include "adv_rewind.h"
#include "adv_read_text.h"
#include "touch_controller.h"
#include "gs_state.h"
#include "vif1_vu1.h"
#include "renderer.h"
#include "display_transform.h"
#include "battle_bg_interp.h"
#include "quad_interp.h"
#include "overlay_ui.h"
#include "gotf_font.h"
#include "force_crash_list.h"
#include "weapon_chart.h"
#include "hle.h"
#include "pss_player.h"
#include "../runtime/video/mpeg2_decoder.h"
#include "png_writer.h"

#if defined(BFE_HAS_TEST_SNIPPETS) && BFE_HAS_TEST_SNIPPETS
#include "test_snippets.h"
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace {

int g_passed = 0;
int g_failed = 0;

#define EXPECT_EQ(actual, expected)                                                               \
    do {                                                                                          \
        auto _a = (actual);                                                                       \
        auto _e = (expected);                                                                     \
        if (_a != _e) {                                                                           \
            std::fprintf(stderr, "  [FAIL] %s:%d: %s != %s (got 0x%llx, expected 0x%llx)\n",      \
                         __FILE__, __LINE__, #actual, #expected,                                  \
                         static_cast<unsigned long long>(_a),                                     \
                         static_cast<unsigned long long>(_e));                                    \
            ++g_failed;                                                                           \
            return;                                                                               \
        }                                                                                         \
    } while (0)

#define EXPECT_FLOAT_EQ(actual, expected)                                                         \
    do {                                                                                          \
        float _a = (actual);                                                                      \
        float _e = (expected);                                                                    \
        if (std::fabs(_a - _e) > 1e-5f) {                                                         \
            std::fprintf(stderr, "  [FAIL] %s:%d: %s != %s (got %f, expected %f)\n",              \
                         __FILE__, __LINE__, #actual, #expected, _a, _e);                         \
            ++g_failed;                                                                           \
            return;                                                                               \
        }                                                                                         \
    } while (0)

void run_test(const char* name, void (*fn)()) {
    int before = g_failed;
    fn();
    if (g_failed == before) {
        std::printf("  [PASS] %s\n", name);
        ++g_passed;
    } else {
        std::printf("  [FAIL] %s\n", name);
    }
}

void test_gpr128_upper_lower_and_zero() {
    bfe::CpuContext ctx;
    ctx.reset();

    // $zero must remain immutable
    ctx.set_u32(0, 0x12345678u);
    ctx.set_u64(0, 0xDEADBEEFCAFEBABEull);
    EXPECT_EQ(ctx.u32(0), 0u);
    EXPECT_EQ(ctx.u64(0), 0ull);

    // 128-bit upper & lower lane layout (little-endian)
    bfe::Gpr128 q{};
    q.d[0] = 0x0123456789ABCDEFull;
    q.d[1] = 0xFEDCBA9876543210ull;
    ctx.set_q(8, q);

    EXPECT_EQ(ctx.r[8].w[0], 0x89ABCDEFu);
    EXPECT_EQ(ctx.r[8].w[1], 0x01234567u);
    EXPECT_EQ(ctx.r[8].w[2], 0x76543210u);
    EXPECT_EQ(ctx.r[8].w[3], 0xFEDCBA98u);
    EXPECT_EQ(ctx.r[8].b[0], 0xEFu);
    EXPECT_EQ(ctx.r[8].b[15], 0xFEu);

    // 32-bit write sign-extends into lower 64 bits and preserves upper 64 bits
    ctx.set_u32(8, 0x80000001u);
    EXPECT_EQ(ctx.u64(8), 0xFFFFFFFF80000001ull);
    EXPECT_EQ(ctx.r[8].d[1], 0xFEDCBA9876543210ull);

    ctx.set_s32(8, 0x7FFFFFFF);
    EXPECT_EQ(ctx.u64(8), 0x000000007FFFFFFFull);
    EXPECT_EQ(ctx.r[8].d[1], 0xFEDCBA9876543210ull);
}

void test_memory_endian_and_unaligned() {
    bfe::EeMemory mem;
    mem.reset();

    // Little-endian byte order check
    mem.write32(0x00100000u, 0x11223344u);
    EXPECT_EQ(mem.read8(0x00100000u), 0x44u);
    EXPECT_EQ(mem.read8(0x00100001u), 0x33u);
    EXPECT_EQ(mem.read8(0x00100002u), 0x22u);
    EXPECT_EQ(mem.read8(0x00100003u), 0x11u);
    EXPECT_EQ(mem.read16(0x00100000u), 0x3344u);
    EXPECT_EQ(mem.read16(0x00100002u), 0x1122u);

    // KSEG0 / KSEG1 / Uncached mirror check
    EXPECT_EQ(mem.read32(0x80100000u), 0x11223344u);
    EXPECT_EQ(mem.read32(0xA0100000u), 0x11223344u);
    EXPECT_EQ(mem.read32(0x20100000u), 0x11223344u);

    // Scratchpad RAM (0x70000000) isolation
    mem.write32(0x70000010u, 0xCAFEBABEu);
    EXPECT_EQ(mem.read32(0x70000010u), 0xCAFEBABEu);
    EXPECT_EQ(mem.read32(0x00000010u), 0u);

    // 128-bit LQ/SQ alignment down to 16-byte boundary
    bfe::Gpr128 src{};
    src.d[0] = 0x1111222233334444ull;
    src.d[1] = 0x5555666677778888ull;
    mem.write128(0x00100104u, src); // unaligned +4 must align to 0x00100100
    bfe::Gpr128 dst = mem.read128(0x0010010Cu);
    EXPECT_EQ(dst.d[0], src.d[0]);
    EXPECT_EQ(dst.d[1], src.d[1]);

    // Unaligned 32-bit SWL/SWR + LWL/LWR roundtrip across offset +1, +2, +3
    for (uint32_t off = 0; off < 4; ++off) {
        uint32_t base = 0x00100200u + off * 16u;
        uint32_t addr = base + off;
        uint32_t val  = 0xA1B2C3D4u + off;
        mem.swl(addr + 3u, val);
        mem.swr(addr, val);
        uint32_t loaded = 0;
        loaded = mem.lwl(addr + 3u, loaded);
        loaded = mem.lwr(addr, loaded);
        EXPECT_EQ(loaded, val);
    }
}

void test_arithmetic_mult_div() {
    bfe::CpuContext ctx;
    ctx.reset();

    // Signed MULT (with R5900 3-operand rd write)
    bfe::mips_mult(ctx, -100000, 50000, 9);
    // -5,000,000,000 = 0xFFFFFFFED5FA0E00 -> hi = -2 (0xFFFFFFFE), lo = 0xD5FA0E00
    EXPECT_EQ(static_cast<uint32_t>(ctx.lo.w[0]), 0xD5FA0E00u);
    EXPECT_EQ(static_cast<int32_t>(ctx.hi.sw[0]), -2);
    EXPECT_EQ(ctx.u32(9), 0xD5FA0E00u);

    // MULT1 writes HI1/LO1 without clobbering HI0/LO0
    bfe::mips_mult1(ctx, 1234, 5678, 10);
    EXPECT_EQ(ctx.lo.sd[1], 7006652ll);
    EXPECT_EQ(ctx.hi.sd[1], 0ll);
    EXPECT_EQ(ctx.u32(10), 7006652u);
    EXPECT_EQ(static_cast<int32_t>(ctx.hi.sw[0]), -2);

    // DIV / DIVU
    bfe::mips_div(ctx, -100, 7);
    EXPECT_EQ(ctx.lo.sd[0], -14ll);
    EXPECT_EQ(ctx.hi.sd[0], -2ll);

    bfe::mips_divu(ctx, 0x80000000u, 2u);
    EXPECT_EQ(ctx.lo.w[0], 0x40000000u);
    EXPECT_EQ(ctx.hi.w[0], 0u);

    // Division by zero should not crash
    bfe::mips_div(ctx, 42, 0);
    EXPECT_EQ(ctx.lo.sd[0], -1ll);
    EXPECT_EQ(ctx.hi.sd[0], 42ll);
}

#if defined(BFE_HAS_TEST_SNIPPETS) && BFE_HAS_TEST_SNIPPETS
void test_recompiled_delay_slot_and_branches() {
    bfe::EeMemory mem;
    bfe::CpuContext ctx;

    // 1. Loop with delay-slot accumulator & decrement: sum(1..10) = 55, sum(1..100) = 5050
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 10u);
    recomp_test_sum(ctx);
    EXPECT_EQ(ctx.u32(2), 55u);

    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 100u);
    recomp_test_sum(ctx);
    EXPECT_EQ(ctx.u32(2), 5050u);

    // 2. Delay slot modifies branch register AFTER condition evaluation
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 5u);
    ctx.set_u32(5, 5u);
    recomp_test_delay_eval(ctx);
    EXPECT_EQ(ctx.u32(2), 104u); // branch taken (5==5), delay slot sets a0=99 -> 99+5=104

    // 3. Branch Likely (BEQL): not taken -> delay slot nullified
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 1u);
    ctx.set_u32(5, 2u);
    ctx.set_u32(2, 10u);
    recomp_test_beql(ctx);
    EXPECT_EQ(ctx.u32(2), 15u); // 777 skipped, 10 + 5 = 15

    // 4. Branch Likely (BEQL): taken -> delay slot executed
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 7u);
    ctx.set_u32(5, 7u);
    ctx.set_u32(2, 10u);
    recomp_test_beql(ctx);
    EXPECT_EQ(ctx.u32(2), 877u); // 777 executed, then +100 = 877
}

void test_recompiled_qword_and_fpu() {
    bfe::EeMemory mem;
    bfe::CpuContext ctx;

    // 128-bit PCPYLD + SQ + LQ
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(4, 0x00101000u);
    ctx.set_u64(5, 0x123456789ABCDEF0ull);
    ctx.set_u64(6, 0x0FEDCBA987654321ull);
    recomp_test_qword(ctx);
    EXPECT_EQ(ctx.r[9].d[0], 0x123456789ABCDEF0ull);
    EXPECT_EQ(ctx.r[9].d[1], 0x0FEDCBA987654321ull);

    // FPU ADD.S + C.LT.S + BC1T
    ctx.reset();
    ctx.mem = &mem;
    ctx.f[12].f = 1.5f;
    ctx.f[14].f = 2.0f;
    ctx.f[16].f = 10.0f;
    recomp_test_fpu(ctx);
    EXPECT_FLOAT_EQ(ctx.f[0].f, 7.0f); // (1.5 + 2.0) * 2
    EXPECT_EQ(ctx.u32(2), 1u);         // 7.0 < 10.0 -> true

    ctx.reset();
    ctx.mem = &mem;
    ctx.f[12].f = 4.0f;
    ctx.f[14].f = 3.0f;
    ctx.f[16].f = 10.0f;
    recomp_test_fpu(ctx);
    EXPECT_FLOAT_EQ(ctx.f[0].f, 14.0f); // (4.0 + 3.0) * 2
    EXPECT_EQ(ctx.u32(2), 0u);          // 14.0 < 10.0 -> false
}
#endif

void test_audio_adx_and_vag_decoders() {
    bfe::AudioMixer mixer;
    EXPECT_EQ(mixer.init(false), true);

    // 1. Synthetic PS2 VAG ADPCM block decode test
    uint8_t vag[32] = {};
    vag[0] = 0x10; // pred=1, shift=0
    vag[1] = 0x00;
    for (int i = 2; i < 16; ++i) vag[i] = 0x35;
    vag[17] = 0x07; // end marker
    std::vector<int16_t> pcm;
    bfe::AudioMixer::decode_vag_adpcm(vag, sizeof(vag), pcm);
    EXPECT_EQ(pcm.size(), 28u);
    bool has_nz = false;
    for (int16_t s : pcm) if (s != 0) { has_nz = true; break; }
    EXPECT_EQ(has_nz, true);

    // 2. Real disc asset decode test (if assets/disc is present)
    namespace fs = std::filesystem;
    if (fs::exists("assets/disc/SE.MSH") && fs::exists("assets/disc/SE.MSB")) {
        EXPECT_EQ(mixer.load_se_bank("assets/disc/SE.MSH", "assets/disc/SE.MSB"), true);
        mixer.play_se(0, 1.0f, 0.0f);
        mixer.play_se(1, 0.8f, -0.5f);
    }
    if (fs::exists("assets/disc/BGM.AFS")) {
        EXPECT_EQ(mixer.load_afs_partition(0, "assets/disc/BGM.AFS"), true);
        EXPECT_EQ(mixer.adxt_start_afs(0x7F200000u, 0, 0), true);
        EXPECT_EQ(mixer.adxt_get_stat(0x7F200000u), 3); // PLAYING
    }
    int16_t out[1024 * 2] = {};
    mixer.mix_frames(out, 1024);
    auto st = mixer.stats();
    EXPECT_EQ(st.frames_mixed, 1024ull);
    if (fs::exists("assets/disc/BGM.AFS") || fs::exists("assets/disc/SE.MSB")) {
        EXPECT_EQ(st.nonzero_samples > 0, true);
    }
    mixer.shutdown();
}

void test_libmc_save_load_roundtrip() {
    namespace fs = std::filesystem;
    std::string test_dir = "logs/mc_unit_test";
    std::error_code ec;
    fs::remove_all(test_dir, ec);

    bfe::clear_hle_hooks();
    bfe::hle_mc_init(test_dir);
    bfe::hle_mc_register_hooks();

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(29, 0x01F00000u);

    auto sync_res = [&]() -> int32_t {
        ctx.set_u32(4, 0);
        ctx.set_u32(5, 0x00100100u);
        ctx.set_u32(6, 0x00100104u);
        if (!bfe::try_invoke_hle(ctx, 0x001fe8b8u) || ctx.s32(2) != 1) return -999;
        return static_cast<int32_t>(mem.read32(0x00100104u));
    };

    // 1. sceMcGetInfo -> formatted PS2 MC (PS2 EE EABI passes 5th arg *format in $t0 = r8)
    ctx.set_u32(4, 0); ctx.set_u32(5, 0);
    ctx.set_u32(6, 0x00100200u); ctx.set_u32(7, 0x00100204u);
    ctx.set_u32(8, 0x00100208u);
    // Put sentinel garbage on stack sp+16 to ensure EABI register r8 is used, not o32 stack
    mem.write32(ctx.u32(29) + 16, 0x001002F0u);
    mem.write32(0x001002F0u, 0xDEADBEEFu);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe9d8u), true);
    EXPECT_EQ(sync_res(), 0);
    EXPECT_EQ(mem.read32(0x00100200u), 2u); // PS2 MC
    EXPECT_EQ(mem.read32(0x00100208u), 1u); // Formatted
    EXPECT_EQ(mem.read32(0x001002F0u), 0xDEADBEEFu); // Stack arg untouched

    // 1b. sceMcGetDir on missing subdir -> -4 (sceMcResNoEntry)
    const char* pat = "/BISLPM-65904/*";
    for (size_t i = 0; i <= std::strlen(pat); ++i) mem.write8(0x00100380u + i, pat[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100380u); ctx.set_u32(7, 0);
    ctx.set_u32(8, 8); ctx.set_u32(9, 0x00100500u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001febc8u), true);
    EXPECT_EQ(sync_res(), -4);

    // 2. sceMcMkdir("/BISLPM-65904")
    const char* dir_name = "/BISLPM-65904";
    for (size_t i = 0; i <= std::strlen(dir_name); ++i) mem.write8(0x00100300u + i, dir_name[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100300u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe3b8u), true);
    EXPECT_EQ(sync_res(), 0);

    // 3. sceMcOpen("/BISLPM-65904/sysdata", CREAT|WRONLY) -> Write -> Close
    const char* file_name = "/BISLPM-65904/sysdata";
    for (size_t i = 0; i <= std::strlen(file_name); ++i) mem.write8(0x00100340u + i, file_name[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100340u); ctx.set_u32(7, 0x202u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe290u), true);
    int32_t fd = sync_res();
    EXPECT_EQ(fd > 0, true);

    const char* payload = "BALDR_FORCE_SAVE_OK";
    uint32_t plen = static_cast<uint32_t>(std::strlen(payload));
    for (uint32_t i = 0; i < plen; ++i) mem.write8(0x00100400u + i, payload[i]);
    ctx.set_u32(4, static_cast<uint32_t>(fd)); ctx.set_u32(5, 0x00100400u); ctx.set_u32(6, plen);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe740u), true);
    EXPECT_EQ(sync_res(), static_cast<int32_t>(plen));

    ctx.set_u32(4, static_cast<uint32_t>(fd));
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe3f0u), true);
    EXPECT_EQ(sync_res(), 0);

    // 4. sceMcGetDir("/BISLPM-65904/*") (PS2 EE EABI: 5th arg maxent in $t0 = r8, 6th arg table in $t1 = r9)
    // Subdirectory listing returns ".", "..", and "sysdata" (3 entries) matching PS2 MCFS behavior
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100380u); ctx.set_u32(7, 0);
    ctx.set_u32(8, 8); ctx.set_u32(9, 0x00100500u);
    mem.write32(ctx.u32(29) + 16, 0);
    mem.write32(ctx.u32(29) + 20, 0);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001febc8u), true);
    EXPECT_EQ(sync_res(), 3);
    EXPECT_EQ(mem.read_cstr(0x00100500u + 0x20u, 32) == ".", true);
    EXPECT_EQ(mem.read_cstr(0x00100540u + 0x20u, 32) == "..", true);
    EXPECT_EQ(mem.read_cstr(0x00100580u + 0x20u, 32) == "sysdata", true);
    EXPECT_EQ(mem.read32(0x00100580u + 0x10u), plen);

    // 5. sceMcOpen(RDONLY) -> Read -> Verify -> Close
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100340u); ctx.set_u32(7, 0x01u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe290u), true);
    int32_t rfd = sync_res();
    EXPECT_EQ(rfd > 0, true);

    ctx.set_u32(4, static_cast<uint32_t>(rfd)); ctx.set_u32(5, 0x00100600u); ctx.set_u32(6, plen);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe628u), true);
    EXPECT_EQ(sync_res(), static_cast<int32_t>(plen));
    for (uint32_t i = 0; i < plen; ++i) {
        EXPECT_EQ(mem.read8(0x00100600u + i), static_cast<uint8_t>(payload[i]));
    }
    ctx.set_u32(4, static_cast<uint32_t>(rfd));
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe3f0u), true);
    EXPECT_EQ(sync_res(), 0);

    fs::remove_all(test_dir, ec);
}

void test_disc_fs_iso9660() {
    namespace fs = std::filesystem;
    std::string test_dir = "logs/iso_unit_test";
    std::error_code ec;
    fs::remove_all(test_dir, ec);
    fs::create_directories(test_dir, ec);

    // Build a minimal valid ISO 9660 image in memory:
    // Sector 16: Primary Volume Descriptor (root dir at LBA 18, size 2048)
    // Sector 17: Volume Descriptor Set Terminator
    // Sector 18: Root directory containing SLPM_659.04;1 (LBA 20) and JYOCHU subdir (LBA 19)
    // Sector 19: JYOCHU directory containing TEST.BIN;1 (LBA 21)
    // Sector 20: SLPM_659.04 payload
    // Sector 21: JYOCHU/TEST.BIN payload
    constexpr size_t kSec = 2048;
    std::vector<uint8_t> iso(22 * kSec, 0);

    auto wr_le32 = [](uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFF);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    auto append_dir_rec = [&](uint8_t* dir_base, size_t& off, uint32_t lba, uint32_t sz,
                              uint8_t flags, const std::string& name) {
        uint8_t nlen = static_cast<uint8_t>(name.size());
        uint8_t rlen = static_cast<uint8_t>(33 + nlen + ((nlen % 2 == 0) ? 1 : 0));
        uint8_t* p = dir_base + off;
        p[0] = rlen;
        wr_le32(p + 2, lba);
        wr_le32(p + 10, sz);
        p[25] = flags;
        p[32] = nlen;
        std::memcpy(p + 33, name.data(), nlen);
        off += rlen;
    };

    // PVD at sector 16
    uint8_t* pvd = iso.data() + 16 * kSec;
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1;
    pvd[156 + 0] = 34;
    wr_le32(pvd + 156 + 2, 18);
    wr_le32(pvd + 156 + 10, kSec);
    pvd[156 + 25] = 0x02;

    // Terminator at sector 17
    uint8_t* term = iso.data() + 17 * kSec;
    term[0] = 255;
    std::memcpy(term + 1, "CD001", 5);
    term[6] = 1;

    const std::string elf_payload = "BFE_ISO_SLPM_PAYLOAD_OK";
    const std::string sub_payload = "SUBDIR_DATA_12345";
    std::memcpy(iso.data() + 20 * kSec, elf_payload.data(), elf_payload.size());
    std::memcpy(iso.data() + 21 * kSec, sub_payload.data(), sub_payload.size());

    // Root dir at sector 18
    size_t roff = 0;
    append_dir_rec(iso.data() + 18 * kSec, roff, 18, kSec, 0x02, std::string(1, '\x00'));
    append_dir_rec(iso.data() + 18 * kSec, roff, 18, kSec, 0x02, std::string(1, '\x01'));
    append_dir_rec(iso.data() + 18 * kSec, roff, 20, static_cast<uint32_t>(elf_payload.size()), 0x00, "SLPM_659.04;1");
    append_dir_rec(iso.data() + 18 * kSec, roff, 19, kSec, 0x02, "JYOCHU");

    // Subdir at sector 19
    size_t soff = 0;
    append_dir_rec(iso.data() + 19 * kSec, soff, 19, kSec, 0x02, std::string(1, '\x00'));
    append_dir_rec(iso.data() + 19 * kSec, soff, 18, kSec, 0x02, std::string(1, '\x01'));
    append_dir_rec(iso.data() + 19 * kSec, soff, 21, static_cast<uint32_t>(sub_payload.size()), 0x00, "TEST.BIN;1");

    std::string iso_path = test_dir + "/baldrforce.iso";
    {
        std::ofstream ofs(iso_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(iso.data()), static_cast<std::streamsize>(iso.size()));
    }

    // Mount directory containing the .iso
    bfe::DiscFs dfs;
    EXPECT_EQ(dfs.mount(test_dir), true);
    EXPECT_EQ(dfs.has_iso(), true);
    EXPECT_EQ(dfs.file_count(), 2u);

    const bfe::DiscFileEntry* e1 = dfs.find("cdrom0:\\SLPM_659.04;1");
    EXPECT_EQ(e1 != nullptr, true);
    EXPECT_EQ(e1->lsn, 20u);
    EXPECT_EQ(e1->from_iso, true);

    std::vector<uint8_t> got1;
    EXPECT_EQ(dfs.read_all("SLPM_659.04", got1), true);
    EXPECT_EQ(std::string(got1.begin(), got1.end()) == elf_payload, true);

    std::vector<uint8_t> got2;
    EXPECT_EQ(dfs.read_all("jyochu\\test.bin;1", got2), true);
    EXPECT_EQ(std::string(got2.begin(), got2.end()) == sub_payload, true);

    std::vector<uint8_t> sec_buf;
    EXPECT_EQ(dfs.read_sectors(21, 1, sec_buf), true);
    EXPECT_EQ(sec_buf.size(), kSec);
    EXPECT_EQ(std::memcmp(sec_buf.data(), sub_payload.data(), sub_payload.size()), 0);

    fs::remove_all(test_dir, ec);
}

struct MockGsRenderer final : public bfe::IRenderer {
    struct Tex { int w = 0; int h = 0; std::vector<uint32_t> px; };
    std::unordered_map<uint64_t, Tex> textures;
    uint64_t last_tex_key = 0;

    const char* backend_name() const override { return "Mock"; }
    bool init(int, int, bool) override { return true; }
    void shutdown() override {}
    void begin_frame() override {}
    void end_frame() override {}
    void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
    void set_scissor(int, int, int, int) override {}
    void set_blend(const bfe::GsBlendState&) override {}
    void set_alpha_test(const bfe::GsAlphaTestState&) override {}
    void set_depth_test(const bfe::GsDepthTestState&) override {}
    void upload_texture(uint64_t key, int width, int height, const uint32_t* rgba8) override {
        Tex t;
        t.w = width;
        t.h = height;
        t.px.assign(rgba8, rgba8 + static_cast<size_t>(width) * static_cast<size_t>(height));
        textures[key] = std::move(t);
    }
    bool has_texture(uint64_t key) const override {
        return textures.find(key) != textures.end();
    }
    void draw_triangles(const bfe::GsVertex*, size_t, uint64_t tex_key, bool textured, bool) override {
        if (textured) last_tex_key = tex_key;
    }
    bool save_png(const std::string&) override { return false; }
    bool pump_events() override { return true; }
};

void test_gs_psmt4_and_clut_points() {
    MockGsRenderer renderer;
    bfe::GsState gs;
    gs.set_renderer(&renderer);

    auto wr_gif_ad = [&](const std::vector<std::pair<uint8_t, uint64_t>>& regs) {
        std::vector<uint8_t> pkt(16u * (1u + regs.size()), 0);
        uint64_t tag_lo = static_cast<uint64_t>(regs.size()) | (1ull << 15) | (1ull << 60); // EOP=1, NREG=1 (A+D)
        uint64_t tag_hi = 0x0Eull;
        std::memcpy(pkt.data(), &tag_lo, 8);
        std::memcpy(pkt.data() + 8, &tag_hi, 8);
        for (size_t i = 0; i < regs.size(); ++i) {
            uint64_t lo = regs[i].second;
            uint64_t hi = regs[i].first;
            std::memcpy(pkt.data() + (1u + i) * 16u, &lo, 8);
            std::memcpy(pkt.data() + (1u + i) * 16u + 8, &hi, 8);
        }
        gs.process_gif_packet(pkt.data(), pkt.size(), true);
    };

    auto wr_gif_image = [&](uint32_t dbp, uint32_t dbw, uint32_t dpsm, uint32_t w, uint32_t h,
                            const std::vector<uint8_t>& bytes) {
        wr_gif_ad({
            { 0x50, (static_cast<uint64_t>(dbp) << 32) | (static_cast<uint64_t>(dbw) << 48) | (static_cast<uint64_t>(dpsm) << 56) },
            { 0x51, 0ull },
            { 0x52, static_cast<uint64_t>(w) | (static_cast<uint64_t>(h) << 32) },
            { 0x53, 0ull },
        });
        size_t qwc = (bytes.size() + 15u) / 16u;
        std::vector<uint8_t> pkt(16u + qwc * 16u, 0);
        uint64_t tag_lo = static_cast<uint64_t>(qwc) | (1ull << 15) | (2ull << 58); // IMAGE
        std::memcpy(pkt.data(), &tag_lo, 8);
        std::memcpy(pkt.data() + 16, bytes.data(), bytes.size());
        gs.process_gif_packet(pkt.data(), pkt.size(), true);
    };

    // 1. Write 32 CLUT entries at cbp=0x1000 (fbp=0x80) using PRIM=POINT batch & write_clut_points_from_vu1
    wr_gif_ad({
        { 0x4C, 0x80ull | (1ull << 16) }, // FRAME_1: fbp=0x80 (tbp=0x1000), fbw=1, fpsm=PSMCT32
        { 0x18, 0ull },                   // XYOFFSET_1 = (0,0)
    });

    // First 16 colors via GIF PACKED POINT batch (entries 0..15)
    {
        std::vector<uint8_t> pkt(16u + 16u * 32u, 0);
        uint64_t tag_lo = 16ull | (1ull << 15) | (1ull << 46) | (0ull << 47) | (2ull << 60); // PRE=1, PRIM=POINT, NREG=2
        uint64_t tag_hi = 0x51ull; // RGBAQ + XYZ2
        std::memcpy(pkt.data(), &tag_lo, 8);
        std::memcpy(pkt.data() + 8, &tag_hi, 8);
        for (int i = 0; i < 16; ++i) {
            uint64_t rgba_lo = static_cast<uint64_t>(10 + i) | (static_cast<uint64_t>(20 + i) << 32);
            uint64_t rgba_hi = static_cast<uint64_t>(30 + i) | (0x80ull << 32);
            uint64_t xyz_lo  = static_cast<uint64_t>(i * 16) | (0ull << 32); // y=0
            std::memcpy(pkt.data() + 16 + i * 32 + 0,  &rgba_lo, 8);
            std::memcpy(pkt.data() + 16 + i * 32 + 8,  &rgba_hi, 8);
            std::memcpy(pkt.data() + 16 + i * 32 + 16, &xyz_lo, 8);
        }
        gs.process_gif_packet(pkt.data(), pkt.size(), true);
    }

    // Next 16 colors (y=1, x=0..15) via write_clut_points_from_vu1
    {
        uint32_t qwords[16 * 4] = {};
        for (int i = 0; i < 16; ++i) {
            qwords[i * 4 + 0] = 100u + static_cast<uint32_t>(i);
            qwords[i * 4 + 1] = 110u + static_cast<uint32_t>(i);
            qwords[i * 4 + 2] = 120u + static_cast<uint32_t>(i);
            qwords[i * 4 + 3] = 0x40u; // PS2 alpha 0x40 -> 0x80
        }
        uint64_t tag_lo = 16ull | (1ull << 15) | (1ull << 46) | (0ull << 47) | (2ull << 60);
        bool ok = gs.write_clut_points_from_vu1(tag_lo, 0x41ull, 0.0f, 1.0f, 16, 1,
                                                 reinterpret_cast<const uint8_t*>(qwords));
        EXPECT_EQ(ok, true);
    }

    // 2. Transfer both PSMT4HL (0x24) and PSMT4HH (0x2C) into the same tbp=0x1180 (8x4 px = 16 bytes each)
    std::vector<uint8_t> hl_bytes(16, 0x21u); // even px=1, odd px=2
    std::vector<uint8_t> hh_bytes(16, 0x43u); // even px=3, odd px=4
    wr_gif_image(0x1180, 1, 0x24, 8, 4, hl_bytes);
    wr_gif_image(0x1180, 1, 0x2C, 8, 4, hh_bytes);

    auto draw_sprite_with_tex0 = [&](uint64_t tex0) {
        wr_gif_ad({
            { 0x4C, 0ull | (10ull << 16) }, // FRAME_1: fbp=0
            { 0x06, tex0 },                 // TEX0_1
            { 0x00, 0x116ull },             // PRIM: SPRITE | TME | FST
            { 0x03, 0ull },                 // UV=(0,0)
            { 0x05, 0ull },                 // XYZ2=(0,0)
            { 0x03, (8u << 4) | ((4u << 4) << 16) },
            { 0x05, ((8u << 4) & 0xFFFFull) | (static_cast<uint64_t>(4u << 4) << 32) },
        });
    };

    // Check PSMT4HL (csa=0) still intact after PSMT4HH write
    uint64_t tex0_hl = 0x1180ull | (1ull << 14) | (0x24ull << 20) | (3ull << 26) | (2ull << 30) |
                       (0x1000ull << 37) | (0ull << 51) | (0ull << 55) | (0ull << 56);
    draw_sprite_with_tex0(tex0_hl);
    auto it_hl = renderer.textures.find(renderer.last_tex_key);
    EXPECT_EQ(it_hl != renderer.textures.end(), true);
    EXPECT_EQ(it_hl->second.px[0], 0xFF000000u | (31u << 16) | (21u << 8) | 11u); // idx 1
    EXPECT_EQ(it_hl->second.px[1], 0xFF000000u | (32u << 16) | (22u << 8) | 12u); // idx 2

    // Check PSMT4HH (csa=0)
    uint64_t tex0_hh0 = 0x1180ull | (1ull << 14) | (0x2Cull << 20) | (3ull << 26) | (2ull << 30) |
                        (0x1000ull << 37) | (0ull << 51) | (0ull << 55) | (0ull << 56);
    draw_sprite_with_tex0(tex0_hh0);
    auto it_hh0 = renderer.textures.find(renderer.last_tex_key);
    EXPECT_EQ(it_hh0 != renderer.textures.end(), true);
    EXPECT_EQ(it_hh0->second.px[0], 0xFF000000u | (33u << 16) | (23u << 8) | 13u); // idx 3
    EXPECT_EQ(it_hh0->second.px[1], 0xFF000000u | (34u << 16) | (24u << 8) | 14u); // idx 4

    // Check PSMT4HH with csa=1 (CSM1 swaps [8..15] and [16..23], so csa=1 idx 3 -> csm1(19)=11 -> x=11,y=0)
    uint64_t tex0_hh1 = tex0_hh0 | (1ull << 56);
    draw_sprite_with_tex0(tex0_hh1);
    auto it_hh1 = renderer.textures.find(renderer.last_tex_key);
    EXPECT_EQ(it_hh1 != renderer.textures.end(), true);
    EXPECT_EQ(it_hh1->second.px[0], 0xFF000000u | (41u << 16) | (31u << 8) | 21u); // idx 11

    // 3. Renderer cache eviction recovery: clearing renderer textures must trigger re-upload on redraw
    uint64_t evicted_key = renderer.last_tex_key;
    uint64_t uploads_before = gs.stats().textures_uploaded;
    renderer.textures.clear();
    EXPECT_EQ(renderer.has_texture(evicted_key), false);
    draw_sprite_with_tex0(tex0_hh1);
    EXPECT_EQ(renderer.has_texture(evicted_key), true);
    EXPECT_EQ(gs.stats().textures_uploaded, uploads_before + 1ull);

    // 4. Verify GIF PACKED PRIM=POINT batch fast path also handles 0x41 (RGBAQ + XYZF2)
    {
        wr_gif_ad({ { 0x4C, 0x80ull | (1ull << 16) }, { 0x18, 0ull } });
        std::vector<uint8_t> pkt(16u + 32u, 0);
        uint64_t tag_lo = 1ull | (1ull << 15) | (1ull << 46) | (0ull << 47) | (2ull << 60);
        uint64_t tag_hi = 0x41ull; // RGBAQ + XYZF2
        std::memcpy(pkt.data(), &tag_lo, 8);
        std::memcpy(pkt.data() + 8, &tag_hi, 8);
        uint64_t rgba_lo = 0x55ull | (0x66ull << 32);
        uint64_t rgba_hi = 0x77ull | (0x80ull << 32);
        uint64_t xyzf_lo = (0ull << 0) | (static_cast<uint64_t>(2u * 16u) << 32); // (0, 2)
        std::memcpy(pkt.data() + 16, &rgba_lo, 8);
        std::memcpy(pkt.data() + 24, &rgba_hi, 8);
        std::memcpy(pkt.data() + 32, &xyzf_lo, 8);
        gs.process_gif_packet(pkt.data(), pkt.size(), true);

        // Bind cbp=0x1000 csa=2 -> csm1(32)=32 -> x=0, y=2 (must match our 0x41 write above)
        uint64_t hh_csa2 = tex0_hh0 | (2ull << 56);
        std::vector<uint8_t> idx0(16, 0x00u);
        wr_gif_image(0x1180, 1, 0x2C, 8, 4, idx0);
        draw_sprite_with_tex0(hh_csa2);
        auto it_csa2 = renderer.textures.find(renderer.last_tex_key);
        EXPECT_EQ(it_csa2 != renderer.textures.end(), true);
        EXPECT_EQ(it_csa2->second.px[0], 0xFF776655u);
    }

    // 5. PSMCT24 (low 24-bit RGB) plane isolation vs co-located PSMT8H/PSMT4HH (high 8-bit)
    {
        std::vector<uint8_t> rgb24(8 * 4 * 3, 0);
        for (size_t i = 0; i < 8 * 4; ++i) {
            rgb24[i * 3 + 0] = 0x12u;
            rgb24[i * 3 + 1] = 0x34u;
            rgb24[i * 3 + 2] = 0x56u;
        }
        wr_gif_image(0x1180, 1, 0x01, 8, 4, rgb24); // PSMCT24 into tbp=0x1180
        uint64_t tex0_rgb24 = 0x1180ull | (1ull << 14) | (0x01ull << 20) | (3ull << 26) | (2ull << 30);
        draw_sprite_with_tex0(tex0_rgb24);
        uint64_t key_rgb24 = renderer.last_tex_key;
        auto it_rgb = renderer.textures.find(key_rgb24);
        EXPECT_EQ(it_rgb != renderer.textures.end(), true);
        EXPECT_EQ(it_rgb->second.px[0], 0xFF563412u);

        // Stream different PSMT8H and PSMT4HH tiles into the same tbp=0x1180 (simulating Start menu UI)
        std::vector<uint8_t> tile_a(8 * 4, 0x01u);
        std::vector<uint8_t> tile_b(8 * 4, 0x02u);
        uint64_t tex0_t8h = 0x1180ull | (1ull << 14) | (0x1Bull << 20) | (3ull << 26) | (2ull << 30) |
                            (0x1000ull << 37);
        wr_gif_image(0x1180, 1, 0x1B, 8, 4, tile_a);
        draw_sprite_with_tex0(tex0_t8h);
        wr_gif_image(0x1180, 1, 0x1B, 8, 4, tile_b);
        draw_sprite_with_tex0(tex0_t8h);

        // Re-drawing PSMCT24 must hit slot cache without re-uploading (high-8bit writes must not dirty low-24bit plane)
        uint64_t ups_before_rgb = gs.stats().textures_uploaded;
        draw_sprite_with_tex0(tex0_rgb24);
        EXPECT_EQ(renderer.last_tex_key, key_rgb24);
        EXPECT_EQ(gs.stats().textures_uploaded, ups_before_rgb);

        // Re-streaming cached PSMT8H tiles via Lazy HWREG must also hit GPU cache with zero re-uploads
        wr_gif_image(0x1180, 1, 0x1B, 8, 4, tile_a);
        draw_sprite_with_tex0(tex0_t8h);
        wr_gif_image(0x1180, 1, 0x1B, 8, 4, tile_b);
        draw_sprite_with_tex0(tex0_t8h);
        EXPECT_EQ(gs.stats().textures_uploaded, ups_before_rgb);
    }
}

void test_audio_ahx_decoder() {
    // Build a valid minimal CRI AHX (encoding=0x10, MPEG-2 Layer II Mono @ 24000 Hz, 1152 samples)
    std::vector<uint8_t> ahx(0x24 + 4 + 18, 0);
    ahx[0] = 0x80; ahx[1] = 0x00;
    ahx[2] = 0x00; ahx[3] = 0x20; // copyright_off = 0x20 -> data_off = 0x24
    ahx[4] = 0x10;                // CRI AHX encoding
    ahx[7] = 0x01;                // 1 channel (mono)
    ahx[8] = 0x00; ahx[9] = 0x00; ahx[10] = 0x5D; ahx[11] = 0xC0; // 24000 Hz
    ahx[12] = 0x00; ahx[13] = 0x00; ahx[14] = 0x04; ahx[15] = 0x80; // 1152 samples
    ahx[18] = 0x06;

    // MPEG-2 Layer II Mono frame header: 0xFFF5E0C0
    ahx[0x24] = 0xFF; ahx[0x25] = 0xF5; ahx[0x26] = 0xE0; ahx[0x27] = 0xC0;

    // Bitwriter starting at byte 0x28:
    size_t bitp = 0x28u * 8u;
    auto wr_bits = [&](uint32_t val, int n) {
        for (int i = n - 1; i >= 0; --i) {
            if ((val >> i) & 1u) {
                ahx[bitp >> 3] |= static_cast<uint8_t>(1u << (7u - (bitp & 7u)));
            }
            ++bitp;
        }
    };
    wr_bits(1u, 4); // sb 0 -> alloc idx 1 (3 levels, 5-bit grouping)
    for (int sb = 1; sb <= 3; ++sb) wr_bits(0u, 4);
    for (int sb = 4; sb <= 10; ++sb) wr_bits(0u, 3);
    for (int sb = 11; sb <= 29; ++sb) wr_bits(0u, 2);
    wr_bits(2u, 2);  // scfsi[0] = 2 (1 shared scale factor)
    wr_bits(10u, 6); // sf[0] = 10
    for (int gr = 0; gr < 12; ++gr) {
        wr_bits(20u, 5); // grouped code 20 -> (+, -, +) in sb 0
    }

    std::vector<int16_t> pcm;
    int sr = 0, ch = 0;
    EXPECT_EQ(bfe::AudioMixer::decode_ahx(ahx.data(), ahx.size(), pcm, sr, ch), true);
    EXPECT_EQ(sr, 24000);
    EXPECT_EQ(ch, 1);
    EXPECT_EQ(pcm.size(), 1152u);
    bool any_nz = false;
    for (int16_t s : pcm) if (s != 0) { any_nz = true; break; }
    EXPECT_EQ(any_nz, true);

    bfe::AudioMixer mixer;
    EXPECT_EQ(mixer.init(false), true);
    EXPECT_EQ(mixer.adxt_start_mem(0x7F200100u, ahx.data(), ahx.size()), true);
    EXPECT_EQ(mixer.adxt_get_stat(0x7F200100u), 3); // PLAYING
    int16_t mix_out[1024 * 2] = {};
    mixer.mix_frames(mix_out, 1024);
    EXPECT_EQ(mixer.stats().voice_plays, 1ull);
    EXPECT_EQ(mixer.stats().nonzero_samples > 0, true);
    mixer.shutdown();
}

void test_vu1_column_strip_merge_and_sprite() {
    struct MockRenderer : bfe::IRenderer {
        int draw_calls = 0;
        size_t total_verts = 0;
        int last_sx0 = -1, last_sy0 = -1, last_sx1 = -1, last_sy1 = -1;
        const char* backend_name() const override { return "Mock"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int x0, int y0, int x1, int y1) override {
            last_sx0 = x0; last_sy0 = y0; last_sx1 = x1; last_sy1 = y1;
        }
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        bool has_texture(uint64_t) const override { return true; }
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        void draw_triangles(const bfe::GsVertex*, size_t count, uint64_t, bool, bool) override {
            ++draw_calls;
            total_verts += count;
        }
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    bfe::EeMemory mem;
    bfe::GsState gs;
    MockRenderer ren;
    gs.set_renderer(&ren);
    bfe::Vif1Vu1 vif;
    vif.attach(&mem, &gs);

    // Upload minimal H3D VU1 signature instructions via VIF MPG
    auto upload_mpg = [&](uint16_t pc, uint32_t lo, uint32_t hi) {
        uint32_t pkt[3] = {
            (0x4Au << 24) | (1u << 16) | pc,
            lo, hi
        };
        vif.process_vif1_words(pkt, 3);
    };
    upload_mpg(0x002u, 0x400000C9u, 0x000002FFu);
    upload_mpg(0x016u, 0x4000010Bu, 0x000002FFu);
    upload_mpg(0x01Au, 0x4000010Du, 0x000002FFu);
    upload_mpg(0x026u, 0x40000026u, 0x000002FFu);
    upload_mpg(0x028u, 0x40000034u, 0x000002FFu);
    upload_mpg(0x06Bu, 0x800306BCu, 0x000002FFu);

    auto unpack_v4_32 = [&](uint32_t dst_qw, const uint32_t* data, uint32_t n_qw) {
        std::vector<uint32_t> pkt;
        pkt.push_back((0x6Cu << 24) | (n_qw << 16) | (dst_qw & 0x3FFu));
        pkt.insert(pkt.end(), data, data + n_qw * 4u);
        vif.process_vif1_words(pkt.data(), pkt.size());
    };

    // Init vu1_mem[0] = offset (0, 0)
    uint32_t zero_qw[4] = { 0, 0, 0, 0 };
    unpack_v4_32(0u, zero_qw, 1u);

    // Init GIFtag templates at 39 (untextured SPRITE: nloop=1, pre=1, prim=6, flg=0, nreg=3, regs=0x551)
    uint64_t spr_lo = 1ull | (1ull << 46) | (6ull << 47) | (3ull << 60);
    uint64_t spr_hi = 0x551ull;
    uint32_t spr_tmpl[4];
    std::memcpy(spr_tmpl, &spr_lo, 8);
    std::memcpy(spr_tmpl + 2, &spr_hi, 8);
    unpack_v4_32(39u, spr_tmpl, 1u);

    // Pre-populate 10 column GIFtags at vu1_mem[51, 53, ..., 69] (nloop=1, flg=0, nreg=1, reg=0xE A+D)
    uint64_t ad_tag_lo = 1ull | (1ull << 60);
    uint64_t ad_tag_hi = 0xEull;
    uint32_t ad_tag[4];
    std::memcpy(ad_tag, &ad_tag_lo, 8);
    std::memcpy(ad_tag + 2, &ad_tag_hi, 8);
    for (uint32_t k = 0; k < 10u; ++k) {
        unpack_v4_32(51u + k * 2u, ad_tag, 1u);
    }

    // Set BASE=100, OFFSET=0; upload column table (vi9=0, vi10=20, 10x SCISSOR_1 [k*64 .. k*64+63] x [0..447])
    uint32_t setup_base[2] = { (0x03u << 24) | 100u, (0x02u << 24) | 0u };
    vif.process_vif1_words(setup_base, 2);
    uint32_t col_data[11 * 4] = {};
    col_data[0] = 0u;  // vi9 = 0
    col_data[1] = 20u; // vi10 = 20 (10 columns * 2 QW)
    for (uint32_t k = 0; k < 10u; ++k) {
        uint64_t sc_val = static_cast<uint64_t>(k * 64u) |
                          (static_cast<uint64_t>(k * 64u + 63u) << 16) |
                          (0ull << 32) | (447ull << 48);
        uint64_t sc_reg = 0x40ull; // SCISSOR_1
        std::memcpy(&col_data[(1u + k) * 4u + 0u], &sc_val, 8);
        std::memcpy(&col_data[(1u + k) * 4u + 2u], &sc_reg, 8);
    }
    unpack_v4_32(100u, col_data, 11u);
    uint32_t mscal_002 = (0x14u << 24) | 0x002u;
    vif.process_vif1_words(&mscal_002, 1);

    // Draw full-screen sprite (x=10..620) via entry 0x020 (vi5=1, 10 columns -> should merge into 1 draw!)
    float p0[4] = { 10.0f, 20.0f, 100.0f, 0.0f };
    float p1[4] = { 620.0f, 400.0f, 100.0f, 0.0f };
    uint32_t col[4] = { 128, 128, 128, 128 };
    uint32_t spr_in[3 * 4];
    std::memcpy(spr_in + 0, p0, 16);
    std::memcpy(spr_in + 4, p1, 16);
    std::memcpy(spr_in + 8, col, 16);
    unpack_v4_32(100u, spr_in, 3u);
    uint32_t mscal_020 = (0x14u << 24) | 0x020u;
    vif.process_vif1_words(&mscal_020, 1);

    EXPECT_EQ(ren.draw_calls, 1);
    EXPECT_EQ(ren.total_verts, 6u);
    EXPECT_EQ(ren.last_sx0, 0);
    EXPECT_EQ(ren.last_sx1, 639);
    EXPECT_EQ(ren.last_sy0, 0);
    EXPECT_EQ(ren.last_sy1, 447);
    EXPECT_EQ(vif.stats().vu1_interp_calls, 0ull);
    EXPECT_EQ(vif.stats().vu1_fast_col_merged, 9ull);
}

void test_gs_multislot_lazy_hwreg_no_flush() {
    struct CountingRen : bfe::IRenderer {
        int uploads = 0;
        int draws = 0;
        const char* backend_name() const override { return "counting"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override { ++uploads; }
        void draw_triangles(const bfe::GsVertex*, size_t, uint64_t, bool, bool) override { ++draws; }
        bool save_png(const std::string&) override { return true; }
        bool pump_events() override { return true; }
    };

    CountingRen ren;
    bfe::GsState gs;
    gs.set_renderer(&ren);

    auto send_reg = [&](uint8_t reg, uint64_t val) {
        uint8_t pkt[32] = {};
        uint64_t tag_lo = 1ull | (1ull << 15) | (1ull << 60); // nloop=1, eop=1, nreg=1
        uint64_t tag_hi = 0x0Eull; // A+D
        uint64_t d_hi = reg;
        std::memcpy(pkt + 0, &tag_lo, 8);
        std::memcpy(pkt + 8, &tag_hi, 8);
        std::memcpy(pkt + 16, &val, 8);
        std::memcpy(pkt + 24, &d_hi, 8);
        gs.process_gif_packet(pkt, sizeof(pkt));
    };

    auto upload_psmt8h = [&](uint32_t dbp, uint32_t w, uint32_t h, uint8_t fill) {
        uint64_t bitblt = (static_cast<uint64_t>(dbp) << 32) | (static_cast<uint64_t>(w / 64) << 48) | (0x1Bull << 56);
        send_reg(0x50, bitblt);
        send_reg(0x51, 0ull);
        send_reg(0x52, static_cast<uint64_t>(w) | (static_cast<uint64_t>(h) << 32));
        send_reg(0x53, 0ull);
        std::vector<uint8_t> img(16 + w * h, fill);
        uint64_t tag_lo = (static_cast<uint64_t>(w * h / 16) & 0x7FFFull) | (1ull << 15) | (2ull << 58); // IMAGE
        uint64_t tag_hi = 0ull;
        std::memcpy(img.data() + 0, &tag_lo, 8);
        std::memcpy(img.data() + 8, &tag_hi, 8);
        gs.process_gif_packet(img.data(), img.size());
    };

    auto draw_sprite = [&](uint64_t tex0) {
        send_reg(0x06, tex0);
        send_reg(0x00, 6ull | (1ull << 4) | (1ull << 8)); // SPRITE | TME | FST
        send_reg(0x01, 0x80808080ull);
        send_reg(0x03, 0ull);
        send_reg(0x05, 0ull);
        send_reg(0x03, (64ull << 4) | ((64ull << 4) << 16));
        send_reg(0x05, (64ull << 4) | ((64ull << 4) << 16));
    };

    // Upload slot A (dbp=0x1000, 128x128) and slot B (dbp=0x1100, 64x64) consecutively -> 0 flushes!
    upload_psmt8h(0x1000u, 128u, 128u, 0x11u);
    upload_psmt8h(0x1100u, 64u, 64u, 0x22u);
    EXPECT_EQ(gs.stats().hwreg_flushes, 0ull);

    // Draw slot A and slot B
    uint64_t texA = 0x1000ull | (2ull << 14) | (0x1Bull << 20) | (7ull << 26) | (7ull << 30) | (0x2000ull << 37);
    uint64_t texB = 0x1100ull | (1ull << 14) | (0x1Bull << 20) | (6ull << 26) | (6ull << 30) | (0x2000ull << 37);
    draw_sprite(texA);
    draw_sprite(texB);

    // Overwrite slot A with a SMALLER texture (64x64 after 128x128 was consumed) -> still 0 flushes!
    upload_psmt8h(0x1000u, 64u, 64u, 0x33u);

    EXPECT_EQ(gs.stats().hwreg_flushes, 0ull);
    EXPECT_EQ(gs.stats().tex_vram_scans, 0ull);
    EXPECT_EQ(ren.draws, 2);
    EXPECT_EQ(ren.uploads, 2);
}

void test_vblank_pacing_extra_vsyncs() {
    struct PacingMockRenderer : bfe::IRenderer {
        std::vector<int> paced_extras;
        const char* backend_name() const override { return "PacingMock"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override { paced_extras.push_back(0); }
        void end_frame_with_pacing(int extra_vsyncs) override { paced_extras.push_back(extra_vsyncs); }
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        void draw_triangles(const bfe::GsVertex*, size_t, uint64_t, bool, bool) override {}
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    bfe::GsState gs;
    PacingMockRenderer ren;
    gs.set_renderer(&ren);

    bfe::HleConfig cfg;
    cfg.gs = &gs;
    cfg.max_vsync = 0;
    bfe::hle_init(cfg);

    constexpr uint32_t kVSyncCounterAddr = 0x00257EB4u;
    constexpr uint32_t kVSyncTargetAddr  = 0x00257EBCu;

    // 1. Default "通常" (target = 1) -> func_001071c8 adds 1 extra VSync -> total 2 VSyncs (30Hz logic / 60fps interp)
    mem.write16(kVSyncCounterAddr, 0);
    mem.write32(kVSyncTargetAddr, 1);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001071c8u), true);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true); // sceGsSyncV

    // 2. "高速" (target = 0) -> 0 extra VSyncs (60Hz logic)
    mem.write16(kVSyncCounterAddr, 0);
    mem.write32(kVSyncTargetAddr, 0);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001071c8u), true);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true);

    // 3. "低速" (target = 2) -> 2 extra VSyncs (20Hz logic / 60fps interp)
    mem.write16(kVSyncCounterAddr, 0);
    mem.write32(kVSyncTargetAddr, 2);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001071c8u), true);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true);

    EXPECT_EQ(ren.paced_extras.size(), 3u);
    EXPECT_EQ(ren.paced_extras[0], 1);
    EXPECT_EQ(ren.paced_extras[1], 0);
    EXPECT_EQ(ren.paced_extras[2], 2);
}

void test_pss_mpeg2_movie_decode() {
    bfe::DiscFs disc_fs;
    if (!disc_fs.mount("assets/disc") || !disc_fs.find("BALD_OP.PSS")) {
        std::printf("  [SKIP] assets/disc/BALD_OP.PSS not present\n");
        return;
    }

    struct CaptureMovieRenderer : bfe::IRenderer {
        int frames = 0;
        int last_w = 0, last_h = 0;
        std::vector<uint32_t> last_frame;
        const char* backend_name() const override { return "MovieCap"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void present_rgba_frame(const uint32_t* rgba8, int w, int h) override {
            ++frames;
            last_w = w;
            last_h = h;
            last_frame.assign(rgba8, rgba8 + static_cast<size_t>(w) * static_cast<size_t>(h));
        }
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        void draw_triangles(const bfe::GsVertex*, size_t, uint64_t, bool, bool) override {}
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    CaptureMovieRenderer ren;
    bfe::AudioMixer audio;
    EXPECT_EQ(audio.init(false), true);

    auto res = bfe::play_pss_movie(&disc_fs, "BALD_OP.PSS", &ren, nullptr, &audio, 150, false);
    EXPECT_EQ(res.played, true);
    EXPECT_EQ(res.video_frames, 150u);
    EXPECT_EQ(ren.frames, 150);
    EXPECT_EQ(ren.last_w, 640);
    EXPECT_EQ(ren.last_h, 448);
    EXPECT_EQ(res.audio_frames > 10000ull, true);

    // Check non-black pixels on decoded frame #150 (around 5.0s into the opening movie)
    uint32_t non_black = 0;
    for (uint32_t px : ren.last_frame) {
        if ((px & 0x00FFFFFFu) != 0u) ++non_black;
    }
    EXPECT_EQ(non_black > 1000u, true);
    std::error_code ec;
    std::filesystem::create_directories("logs", ec);
    bfe::write_rgba8_png("logs/op_movie_frame150.png", ren.last_w, ren.last_h,
                         reinterpret_cast<const uint8_t*>(ren.last_frame.data()));
    audio.shutdown();
}

void test_cstream_play_se_hook() {
    bfe::DiscFs disc_fs;
    if (!disc_fs.mount("assets/disc") || !disc_fs.find("SE.MSH") || !disc_fs.find("SE.MSB")) {
        std::printf("  [SKIP] assets/disc/SE.MSH or SE.MSB not present\n");
        return;
    }

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    bfe::AudioMixer audio;
    EXPECT_EQ(audio.init(false), true);

    bfe::HleConfig cfg;
    cfg.disc_root = "assets/disc";
    cfg.audio = &audio;
    bfe::hle_init(cfg);

    // Call CStream_PlaySe (0x00119860): a1=se_id=0, a2=voice=0, a3=vol_l=16383, t0=vol_r=16383, t1=pitch=1881 (22050Hz)
    ctx.set_u32(4, 0x00250000u);
    ctx.set_s32(5, 0);
    ctx.set_s32(6, 0);
    ctx.set_s32(7, 16383);
    ctx.set_s32(8, 16383);
    ctx.set_s32(9, 1881);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00119860u), true);
    EXPECT_EQ(ctx.s32(2), 0);
    EXPECT_EQ(audio.stats().se_plays, 1ull);

    // Mix 1024 stereo frames and confirm non-zero audio output
    std::vector<int16_t> pcm(1024 * 2, 0);
    audio.mix_frames(pcm.data(), 1024);
    EXPECT_EQ(audio.stats().nonzero_samples > 0ull, true);

    // Call CStream_StopSe (0x00119b18): a1=voice=0
    ctx.set_s32(5, 0);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00119b18u), true);
    EXPECT_EQ(ctx.s32(2), 0);
    audio.shutdown();
}

void test_mpeg2_yuv420_field_separation() {
    // 1. Verify yuv420_to_rgba8_fields matches yuv420_to_rgba8_rows on even/odd scanlines bit-for-bit
    constexpr int W = 32, H = 16;
    std::vector<uint8_t> y(W * H), cb((W / 2) * (H / 2)), cr((W / 2) * (H / 2));
    for (int r = 0; r < H; ++r) {
        for (int c = 0; c < W; ++c) y[r * W + c] = static_cast<uint8_t>((r * 17 + c * 5 + 16) & 0xFF);
    }
    for (size_t i = 0; i < cb.size(); ++i) {
        cb[i] = static_cast<uint8_t>((64 + i * 3) & 0xFF);
        cr[i] = static_cast<uint8_t>((192 - i * 2) & 0xFF);
    }
    std::vector<uint32_t> full(W * H), top(W * (H / 2)), bot(W * (H / 2));
    bfe::Mpeg2Decoder::yuv420_to_rgba8_rows(y.data(), cb.data(), cr.data(), W, 0, H, full.data());
    bfe::Mpeg2Decoder::yuv420_to_rgba8_fields(y.data(), cb.data(), cr.data(), W, H, top.data(), bot.data());
    for (int fy = 0; fy < H / 2; ++fy) {
        for (int c = 0; c < W; ++c) {
            EXPECT_EQ(top[fy * W + c], full[(fy * 2) * W + c]);
            EXPECT_EQ(bot[fy * W + c], full[(fy * 2 + 1) * W + c]);
        }
    }

    // 2. Verify BALD_HKK.PSS reports interlaced=true via YUV present path
    bfe::DiscFs disc_fs;
    if (!disc_fs.mount("assets/disc") || !disc_fs.find("BALD_HKK.PSS")) return;

    struct YuvCheckRenderer : bfe::IRenderer {
        int frames = 0;
        int interlaced_frames = 0;
        const char* backend_name() const override { return "YuvCheck"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        bool supports_yuv420_present() const override { return true; }
        void present_yuv420_frame(const uint8_t*, const uint8_t*, const uint8_t*,
                                  int w, int h, bool interlaced, bool) override {
            if (w == 640 && h == 448) {
                ++frames;
                if (interlaced) ++interlaced_frames;
            }
        }
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        void draw_triangles(const bfe::GsVertex*, size_t, uint64_t, bool, bool) override {}
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    YuvCheckRenderer ren;
    auto res = bfe::play_pss_movie(&disc_fs, "BALD_HKK.PSS", &ren, nullptr, nullptr, 15, false);
    EXPECT_EQ(res.played, true);
    EXPECT_EQ(ren.frames, 15);
    EXPECT_EQ(ren.interlaced_frames, 15);
}

void test_app_config_and_ui_controller() {
    std::string cfg_path = "logs/test_bfe_config.ini";
    std::error_code ec;
    std::filesystem::remove(cfg_path, ec);

    // 1. Config persistence roundtrip
    {
        bfe::AppConfig cfg;
        cfg.adv_display_mode = bfe::AdvDisplayMode::WIDE_16_9;
        cfg.touch_enabled = false;
        cfg.battle_widescreen = true;
        cfg.wallpaper_enabled = false;
        cfg.voice_continue = true;
        cfg.cross_route_read_skip = false;
        cfg.fast_save_screen = false;
        cfg.wallpaper_path = "ux0:/data/baldrforce/wallpaper.png";
        EXPECT_EQ(cfg.save(cfg_path), true);

        bfe::AppConfig loaded;
        EXPECT_EQ(loaded.load(cfg_path), true);
        EXPECT_EQ(loaded.adv_display_mode == bfe::AdvDisplayMode::WIDE_16_9, true);
        EXPECT_EQ(loaded.touch_enabled, false);
        EXPECT_EQ(loaded.battle_widescreen, true);
        EXPECT_EQ(loaded.wallpaper_enabled, false);
        EXPECT_EQ(loaded.voice_continue, true);
        EXPECT_EQ(loaded.cross_route_read_skip, false);
        EXPECT_EQ(loaded.fast_save_screen, false);
        EXPECT_EQ(loaded.wallpaper_path == "ux0:/data/baldrforce/wallpaper.png", true);
    }

    // 2. Overlay menu (L1+R1+SELECT), SELECT hold toggle, and ADV 16:9 D-Pad scroll
    std::filesystem::remove(cfg_path, ec);
    bfe::AppUiController ui;
    ui.init(cfg_path, "assets/wallpaper.png");
    ui.set_scene_state(bfe::SceneMode::AdvNormal, false);
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);

    // Open overlay menu with L1+R1+SELECT -> suppresses game buttons
    uint16_t combo = bfe::PS2_BTN_L1 | bfe::PS2_BTN_R1 | bfe::PS2_BTN_SELECT;
    EXPECT_EQ(ui.process_pad_input(combo), 0u);
    EXPECT_EQ(ui.is_menu_open(), true);
    // Release combo, press CIRCLE on item 0 (ADV Display Mode) -> switches to 16:9
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::WIDE_16_9, true);
    EXPECT_EQ(ui.config().voice_continue, false);
    // Navigate down 3 items to item 3 (VOICE CONTINUE) and toggle ON with CIRCLE
    for (int step = 0; step < 3; ++step) {
        EXPECT_EQ(ui.process_pad_input(0), 0u);
        EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    }
    EXPECT_EQ(ui.display_config().overlay.cursor, 3);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().voice_continue, true);
    EXPECT_EQ(ui.config().cross_route_read_skip, true);
    // Navigate down to item 4 (CROSS-ROUTE SKIP) and toggle OFF -> ON with CIRCLE
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    EXPECT_EQ(ui.display_config().overlay.cursor, 4);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().cross_route_read_skip, false);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().cross_route_read_skip, true);
    // Navigate down to item 5 (FAST SAVE SCREEN, default ON) and toggle OFF -> ON with CIRCLE
    EXPECT_EQ(ui.config().fast_save_screen, true);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    EXPECT_EQ(ui.display_config().overlay.cursor, 5);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().fast_save_screen, false);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.config().fast_save_screen, true);
    // Navigate down to item 6 (WEAPON DEV CHART), open with CIRCLE, switch tab, close with CROSS
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    EXPECT_EQ(ui.display_config().overlay.cursor, 6);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.is_chart_open(), true);
    EXPECT_EQ(ui.display_config().overlay.chart_tab, 0);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_R1), 0u);
    EXPECT_EQ(ui.display_config().overlay.chart_tab, 1);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CROSS), 0u);
    EXPECT_EQ(ui.is_chart_open(), false);
    EXPECT_EQ(ui.is_menu_open(), true);
    // Navigate down to item 7 (FORCE CRASH LIST), open with CIRCLE, switch tab, move right, close with CROSS
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    EXPECT_EQ(ui.display_config().overlay.cursor, 7);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.is_fc_list_open(), true);
    EXPECT_EQ(ui.display_config().overlay.fc_tab, 0);
    EXPECT_EQ(ui.display_config().overlay.fc_selected_id, 0);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_RIGHT), 0u);
    EXPECT_EQ(ui.display_config().overlay.fc_selected_id, 1);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_R1), 0u);
    EXPECT_EQ(ui.display_config().overlay.fc_tab, 1);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CROSS), 0u);
    EXPECT_EQ(ui.is_fc_list_open(), false);
    EXPECT_EQ(ui.is_menu_open(), true);
    // Navigate down to item 8 (CLOSE MENU) and close with CIRCLE
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_DOWN), 0u);
    EXPECT_EQ(ui.display_config().overlay.cursor, 8);
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.is_menu_open(), false);
    EXPECT_EQ(ui.process_pad_input(0), 0u);

    // ADV 16:9 D-Pad Up scrolls background up and consumes UP from game
    float y0 = ui.adv_scroll_y();
    uint16_t out_btn = ui.process_pad_input(bfe::PS2_BTN_UP);
    EXPECT_EQ(out_btn, 0u);
    EXPECT_EQ(ui.adv_scroll_y() < y0, true);

    // In AdvModal (choices/backlog), D-Pad Up passes through to game and does NOT scroll
    float y_before_modal = ui.adv_scroll_y();
    ui.set_scene_state(bfe::SceneMode::AdvModal, false);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_UP), bfe::PS2_BTN_UP);
    EXPECT_EQ(ui.adv_scroll_y(), y_before_modal);

    // SELECT hold for 30 frames in ADV toggles display mode back to 4:3
    ui.set_scene_state(bfe::SceneMode::AdvNormal, false);
    ui.process_pad_input(0);
    for (int f = 0; f < 30; ++f) {
        ui.process_pad_input(bfe::PS2_BTN_SELECT);
    }
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);

    // 3. R1 hold vs R1+SELECT skip mode toggle (same behavior as left swipe)
    ui.process_pad_input(0);
    // R1 alone: hold-only skip (does not latch adv_skip_active)
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_R1), bfe::PS2_BTN_R1);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    EXPECT_EQ(ui.process_pad_input(0), 0u);

    // R1+SELECT in AdvNormal (even with touch disabled) toggles skip ON and holds R1
    ui.mutable_config().touch_enabled = false;
    uint16_t skip_combo = bfe::PS2_BTN_R1 | bfe::PS2_BTN_SELECT;
    EXPECT_EQ((ui.process_pad_input(skip_combo) & bfe::PS2_BTN_R1) != 0, true);
    EXPECT_EQ(ui.is_adv_skip_active(), true);
    EXPECT_EQ(ui.display_config().overlay.toast_text == "SKIP MODE: ON", true);
    // Holding R1+SELECT for 35 frames must NOT trigger SELECT-hold 4:3<->16:9 toggle
    for (int f = 0; f < 35; ++f) {
        ui.process_pad_input(skip_combo);
    }
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);
    // Releasing all buttons keeps R1 injected
    EXPECT_EQ(ui.process_pad_input(0), bfe::PS2_BTN_R1);
    EXPECT_EQ(ui.is_adv_skip_active(), true);

    // Pressing R1+SELECT again toggles skip OFF and immediately suppresses R1 until released
    EXPECT_EQ((ui.process_pad_input(skip_combo) & bfe::PS2_BTN_R1) == 0, true);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    EXPECT_EQ(ui.display_config().overlay.toast_text == "SKIP MODE: OFF", true);
    EXPECT_EQ((ui.process_pad_input(bfe::PS2_BTN_R1) & bfe::PS2_BTN_R1) == 0, true);
    EXPECT_EQ(ui.process_pad_input(0), 0u);

    // CIRCLE cancels active skip without passing CIRCLE through to the game
    ui.process_pad_input(skip_combo);
    ui.process_pad_input(0);
    EXPECT_EQ(ui.is_adv_skip_active(), true);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    EXPECT_EQ(ui.display_config().overlay.toast_text == "SKIP MODE: OFF", true);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u); // still suppressed until release
    EXPECT_EQ(ui.process_pad_input(0), 0u);

    // TRIANGLE cancels active skip AND passes TRIANGLE through for auto mode toggle
    ui.process_pad_input(skip_combo);
    ui.process_pad_input(0);
    EXPECT_EQ(ui.is_adv_skip_active(), true);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_TRIANGLE), bfe::PS2_BTN_TRIANGLE);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    EXPECT_EQ(ui.process_pad_input(0), 0u);

    // Chord safety with L1+R1+SELECT: if R1+SELECT lands 1 frame before L1, undo the skip toggle
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    ui.process_pad_input(skip_combo);
    EXPECT_EQ(ui.is_adv_skip_active(), true);
    EXPECT_EQ(ui.process_pad_input(combo), 0u); // L1 added -> opens menu & reverts skip toggle
    EXPECT_EQ(ui.is_menu_open(), true);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    // Releasing L1 first (leaving R1+SELECT held) must NOT toggle skip
    ui.process_pad_input(skip_combo);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    // Close menu with L1+R1+SELECT then release L1 first -> still no false skip toggle
    ui.process_pad_input(0);
    ui.process_pad_input(combo);
    EXPECT_EQ(ui.is_menu_open(), false);
    ui.process_pad_input(skip_combo);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    ui.process_pad_input(0);

    // Outside AdvNormal (Battle / backlog), R1+SELECT does not activate skip and active skip auto-cancels
    ui.process_pad_input(skip_combo);
    ui.process_pad_input(0);
    EXPECT_EQ(ui.is_adv_skip_active(), true);
    ui.set_scene_state(bfe::SceneMode::Battle, false);
    EXPECT_EQ(ui.is_adv_skip_active(), false);
    EXPECT_EQ((ui.process_pad_input(skip_combo) & bfe::PS2_BTN_R1) != 0, true);
    EXPECT_EQ(ui.is_adv_skip_active(), false);

    std::filesystem::remove(cfg_path, ec);
}

void test_adv_touch_gestures() {
    bfe::TouchController tc;
    auto make_1 = [](float x, float y) {
        bfe::TouchState t{};
        t.count = 1;
        t.points[0] = { true, x, y };
        return t;
    };
    auto make_2 = [](float x0, float y0, float x1, float y1) {
        bfe::TouchState t{};
        t.count = 2;
        t.points[0] = { true, x0, y0 };
        t.points[1] = { true, x1, y1 };
        return t;
    };
    bfe::TouchState none{};

    // 1. Tap in AdvNormal -> CIRCLE (advance text)
    tc.update(make_1(0.5f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a1 = tc.update(none, bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ((a1.injected_buttons & bfe::PS2_BTN_CIRCLE) != 0, true);
    for (int i = 0; i < 4; ++i) tc.update(none, bfe::SceneMode::AdvNormal, false, true);

    // 2. Swipe Up -> Open Backlog (native menu item id=3)
    tc.update(make_1(0.5f, 0.6f), bfe::SceneMode::AdvNormal, false, true);
    auto a2 = tc.update(make_1(0.5f, 0.4f), bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ(a2.request_open_backlog, true);
    for (int i = 0; i < 4; ++i) tc.update(none, bfe::SceneMode::AdvNormal, false, true);

    // 3. Swipe Down -> hide message window
    tc.update(make_1(0.5f, 0.4f), bfe::SceneMode::AdvNormal, false, true);
    auto a3 = tc.update(make_1(0.5f, 0.6f), bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ(a3.request_hide_window, true);
    tc.update(none, bfe::SceneMode::AdvHideWindow, false, true);

    // 4. Tap while window hidden -> restore window
    tc.update(make_1(0.5f, 0.5f), bfe::SceneMode::AdvHideWindow, false, true);
    auto a4 = tc.update(none, bfe::SceneMode::AdvHideWindow, false, true);
    EXPECT_EQ(a4.request_show_window, true);

    // 5. Tap while backlog open -> CROSS (close backlog)
    tc.update(make_1(0.5f, 0.5f), bfe::SceneMode::AdvModal, true, true);
    auto a5 = tc.update(none, bfe::SceneMode::AdvModal, true, true);
    EXPECT_EQ((a5.injected_buttons & bfe::PS2_BTN_CROSS) != 0, true);
    for (int i = 0; i < 4; ++i) tc.update(none, bfe::SceneMode::AdvNormal, false, true);

    // 6. Swipe Right -> TRIANGLE (auto mode toggle)
    tc.update(make_1(0.4f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a6 = tc.update(make_1(0.6f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ((a6.injected_buttons & bfe::PS2_BTN_TRIANGLE) != 0, true);
    for (int i = 0; i < 4; ++i) tc.update(none, bfe::SceneMode::AdvNormal, false, true);

    // 7. Swipe Left -> Skip mode ON (holds R1), then tap cancels skip
    tc.update(make_1(0.6f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a7 = tc.update(make_1(0.4f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ((a7.injected_buttons & bfe::PS2_BTN_R1) != 0, true);
    EXPECT_EQ(tc.is_skip_active(), true);
    tc.update(none, bfe::SceneMode::AdvNormal, false, true);
    tc.update(make_1(0.5f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a7_cancel = tc.update(none, bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ(tc.is_skip_active(), false);
    EXPECT_EQ((a7_cancel.injected_buttons & bfe::PS2_BTN_CIRCLE) == 0, true);

    // 8. 2-Finger Tap -> toggle ADV display mode
    tc.update(make_2(0.3f, 0.5f, 0.7f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a8 = tc.update(none, bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ(a8.request_toggle_adv_display, true);

    // 9. Shared skip state: preserved when touch_enabled=false, cancelled on tap when touch_enabled=true
    tc.set_skip_active(true);
    tc.update(none, bfe::SceneMode::AdvNormal, false, false);
    EXPECT_EQ(tc.is_skip_active(), true);
    tc.update(make_1(0.5f, 0.5f), bfe::SceneMode::AdvNormal, false, true);
    auto a9 = tc.update(none, bfe::SceneMode::AdvNormal, false, true);
    EXPECT_EQ(tc.is_skip_active(), false);
    EXPECT_EQ((a9.injected_buttons & bfe::PS2_BTN_CIRCLE) == 0, true);
}

void test_display_transform_and_wallpaper() {
    bfe::DisplayConfig disp{};
    disp.adv_mode = bfe::AdvDisplayMode::FIT_4_3;
    disp.scene_mode = bfe::SceneMode::AdvNormal;
    disp.wallpaper_enabled = true;

    // 1. 4:3 fit on 960x544 (~725.33x544 centered, ~117.33px sidebars)
    auto tr43 = bfe::compute_screen_transform(960, 544, disp, false);
    EXPECT_EQ(std::fabs((640.0f * tr43.sx) - (544.0f * 4.0f / 3.0f)) < 0.1f, true);
    EXPECT_EQ(std::fabs(tr43.ox - 117.333f) < 0.2f, true);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, disp), true);

    // 2. ADV 16:9: painter-order separation — all background/event-CG/event-battle draws
    //    (including lower-band tiles at y >= 290) zoom to 960x672 until the message window starts.
    disp.adv_mode = bfe::AdvDisplayMode::WIDE_16_9;
    disp.adv_scroll_y = 0.0f;
    bool ui_started = false;
    bfe::GsVertex bg_v[3]       = { {0, 0, 0.0f}, {640, 0, 0.0f}, {640, 448, 0.0f} };
    bfe::GsVertex lower_cg_v[3] = { {64, 320, 0.0f}, {128, 320, 0.0f}, {128, 448, 0.0f} };
    bfe::GsVertex lower_btl[3]  = { {200, 360, 0.0f}, {216, 360, 0.0f}, {216, 376, 0.0f} };
    bfe::GsVertex msg_frame[3]  = { {31, 317.3f, 0.0f}, {141, 317.3f, 0.0f}, {141, 335.1f, 0.0f} };
    bfe::GsVertex msg_text[3]   = { {104, 349.1f, 0.0f}, {122, 349.1f, 0.0f}, {122, 369.6f, 0.0f} };
    bfe::GsVertex border_r[3]   = { {640, -93.4f, 0.0f}, {740, -93.4f, 0.0f}, {740, 541.3f, 0.0f} };
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(lower_cg_v, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(lower_btl, 3, true, disp, ui_started), true);
    EXPECT_EQ(ui_started, false);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(msg_frame, 3, true, disp, ui_started), false);
    EXPECT_EQ(ui_started, true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(msg_text, 3, true, disp, ui_started), false);
    // Offscreen border mask and fullscreen fade stay in 16:9 space even after UI starts
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(border_r, 3, false, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, false, disp, ui_started), true);

    auto tr_bg_mid = bfe::compute_screen_transform(960, 544, disp, true);
    EXPECT_EQ(std::fabs(tr_bg_mid.sx - 1.5f) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_bg_mid.oy - (-64.0f)) < 0.1f, true);
    disp.adv_scroll_y = -1.0f;
    auto tr_bg_top = bfe::compute_screen_transform(960, 544, disp, true);
    EXPECT_EQ(std::fabs(tr_bg_top.oy - 0.0f) < 0.1f, true);
    disp.adv_scroll_y = +1.0f;
    auto tr_bg_bot = bfe::compute_screen_transform(960, 544, disp, true);
    EXPECT_EQ(std::fabs(tr_bg_bot.oy - (-128.0f)) < 0.1f, true);

    // 2b. Menus, Save/Load, and Backlog (SceneMode::AdvModal) MUST stay 4:3 even when ADV 16:9 is ON
    disp.scene_mode = bfe::SceneMode::AdvModal;
    disp.adv_backlog_open = false;
    ui_started = false;
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, true, disp, ui_started), false);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, disp), true);
    disp.adv_backlog_open = true;
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, true, disp, ui_started), false);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, disp), true);

    // 3. Battle true widescreen hack (848x448 -> 960x544, always active even when ADV 16:9 is OFF)
    //    Keeps original 4:3 horizontal pixel size (sx ~= 1.132 vs 1.133) while expanding horizontal FOV.
    disp.adv_mode = bfe::AdvDisplayMode::FIT_4_3;
    disp.scene_mode = bfe::SceneMode::Battle;
    disp.battle_widescreen = false; // Ignored: battle always expands
    disp.battle_virt_w = bfe::kBattleWideVirtW;
    auto tr_btl = bfe::compute_screen_transform(960, 544, disp, false);
    EXPECT_EQ(std::fabs(tr_btl.sx - (960.0f / 848.0f)) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_btl.sx - tr43.sx) < 0.005f, true);
    EXPECT_EQ(std::fabs(tr_btl.sy - tr43.sy) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_btl.ox) < 0.001f, true);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, disp), false);

    // 4. Wallpaper generation + PNG write/read roundtrip + OverlayUiCanvas
    std::vector<uint32_t> wp;
    bfe::generate_default_wallpaper(64, 36, wp);
    EXPECT_EQ(wp.size(), static_cast<size_t>(64 * 36));
    std::string wp_png = "logs/test_wallpaper_rt.png";
    EXPECT_EQ(bfe::write_rgba8_png(wp_png, 64, 36, reinterpret_cast<const uint8_t*>(wp.data())), true);
    int rw = 0, rh = 0;
    std::vector<uint32_t> loaded_wp;
    EXPECT_EQ(bfe::read_rgba8_png(wp_png, rw, rh, loaded_wp), true);
    EXPECT_EQ(rw, 64);
    EXPECT_EQ(rh, 36);
    EXPECT_EQ(loaded_wp.size(), wp.size());
    EXPECT_EQ(loaded_wp[0], wp[0]);
    EXPECT_EQ(loaded_wp[wp.size() - 1], wp[wp.size() - 1]);
    std::error_code ec;
    std::filesystem::remove(wp_png, ec);

    std::vector<uint32_t> menu_px, toast_px;
    bfe::AppConfig ac{};
    bfe::OverlayUiCanvas::render_menu(disp, ac, menu_px);
    bfe::OverlayUiCanvas::render_toast("ADV DISPLAY: 16:9 WIDE", toast_px);
    EXPECT_EQ(menu_px.size(), static_cast<size_t>(bfe::OverlayUiCanvas::kMenuW * bfe::OverlayUiCanvas::kMenuH));
    EXPECT_EQ(toast_px.size(), static_cast<size_t>(bfe::OverlayUiCanvas::kToastW * bfe::OverlayUiCanvas::kToastH));
}

void test_adv_scene_detection_continuity() {
    bfe::EeMemory mem;
    bfe::reset_scene_detector_state();

    constexpr uint32_t kMenuObj = 0x01DDC620u;
    auto check = [&](bfe::SceneMode expected_mode, bool expected_backlog = false) {
        bfe::SceneMode m = bfe::SceneMode::Other;
        bool bl = false;
        bfe::detect_game_scene(&mem, m, bl);
        EXPECT_EQ(static_cast<int>(m), static_cast<int>(expected_mode));
        EXPECT_EQ(bl, expected_backlog);
    };

    // 1. Boot / logos (menu_obj == 0) -> Other (4:3)
    mem.write32(0x00299c44u, 0u);
    mem.write32(0x002e2908u, 0u);
    mem.write32(0x002e2ba8u, 0u);
    mem.write32(0x002e2bacu, 0u);
    check(bfe::SceneMode::Other);

    // 2. Pre-title OP movie & title fade-in & title screen -> all Other (4:3)
    mem.write32(0x002e2908u, kMenuObj);
    mem.write16(kMenuObj + 34u, 0u);
    for (uint32_t s : {0u, 1u, 17u, 1u, 3u, 19u}) {
        mem.write32(0x002e2bacu, s);
        check(bfe::SceneMode::Other);
    }

    // 3. Enter ADV story (window open -> text wait) -> AdvNormal (16:9)
    mem.write32(0x002e2bacu, 4u);
    check(bfe::SceneMode::AdvNormal);
    mem.write32(0x002e2bacu, 2u);
    check(bfe::SceneMode::AdvNormal);

    // 4. Transient ADV states (line advance, fade, wait, stand anim, script gap) must NOT drop to Other
    for (uint32_t s : {5u, 4u, 2u, 13u, 14u, 3u, 10u, 11u, 12u, 1u, 0u, 6u, 7u, 8u, 25u, 40u, 45u}) {
        mem.write32(0x002e2bacu, s);
        check(bfe::SceneMode::AdvNormal);
    }

    // 5. Backlog / in-game menu / choices -> AdvModal (4:3), then resume seamlessly even on sub_st=1/3
    mem.write16(kMenuObj + 34u, 7u);
    check(bfe::SceneMode::AdvModal, true);
    mem.write16(kMenuObj + 34u, 2u);
    mem.write32(0x002e2ba8u, 2u);
    check(bfe::SceneMode::AdvModal, false);
    // Closing START menu transitions menu_st=0 with main_st=4 for ~9 frames before main_st=0;
    // must remain AdvNormal (16:9) without flickering to 4:3 (Other).
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(0x002e2ba8u, 4u);
    mem.write32(0x002e2bacu, 2u);
    check(bfe::SceneMode::AdvNormal, false);
    mem.write32(0x002e2ba8u, 0u);
    mem.write16(kMenuObj + 34u, 4u);
    check(bfe::SceneMode::AdvHideWindow, false);
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(0x002e2bacu, 9u);
    check(bfe::SceneMode::AdvModal, false);
    mem.write32(0x002e2bacu, 1u);
    check(bfe::SceneMode::AdvNormal, false);

    // 6. Battle -> post-battle weapon growth/result screen (main_st=0, sub_st=1) must stay 4:3 (Other),
    //    then resume 16:9 (AdvNormal) once ADV dialogue anchor (sub_st=4/2) begins.
    mem.write32(0x00299c44u, 1u);
    mem.write32(0x002e2bacu, 16u);
    check(bfe::SceneMode::Battle);
    mem.write32(0x00299c44u, 0u);
    for (uint32_t s : {1u, 0u, 1u}) {
        mem.write32(0x002e2bacu, s);
        check(bfe::SceneMode::Other);
    }
    for (uint32_t s : {4u, 2u, 3u, 1u}) {
        mem.write32(0x002e2bacu, s);
        check(bfe::SceneMode::AdvNormal);
    }

    // 7. Return to Title (sub_st=19) clears ADV latch so subsequent pre-title fades stay 4:3
    mem.write32(0x002e2bacu, 19u);
    check(bfe::SceneMode::Other);
    mem.write32(0x002e2bacu, 3u);
    check(bfe::SceneMode::Other);
}

void test_adv_stand_4_3_and_event_battle_wide() {
    // 1. ADV 16:9: Character stand vertices tagged with z < 0.0f MUST stay 4:3 (and never set adv_ui_started),
    //    while backgrounds/event-CGs zoom to 960x672 and scroll vertically.
    bfe::DisplayConfig disp{};
    disp.adv_mode = bfe::AdvDisplayMode::WIDE_16_9;
    disp.scene_mode = bfe::SceneMode::AdvNormal;
    disp.adv_scroll_y = +0.5f;
    disp.wallpaper_enabled = true;

    bool ui_started = false;
    bfe::GsVertex bg_v[3]    = { {0, 0, 0.0f}, {64, 0, 0.0f}, {64, 238.9f, 0.0f} };
    bfe::GsVertex stand_v[3] = { {180, 40, -1.0f}, {460, 40, -1.0f}, {460, 448, -1.0f} };
    bfe::GsVertex cg_low[3]  = { {0, 238.9f, 0.0f}, {64, 238.9f, 0.0f}, {64, 448.0f, 0.0f} };
    bfe::GsVertex msg_v[3]   = { {31, 317.3f, 0.0f}, {141, 317.3f, 0.0f}, {141, 335.1f, 0.0f} };

    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(stand_v, 3, true, disp, ui_started), false);
    EXPECT_EQ(ui_started, false); // Stand must not prematurely trigger UI layer
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(cg_low, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(msg_v, 3, true, disp, ui_started), false);
    EXPECT_EQ(ui_started, true);

    // Stand uses 4:3 fit transform (fixed on screen regardless of adv_scroll_y)
    auto tr_stand = bfe::compute_screen_transform(960, 544, disp, false);
    EXPECT_EQ(std::fabs(tr_stand.ox - 117.333f) < 0.2f, true);
    EXPECT_EQ(std::fabs(tr_stand.oy) < 0.001f, true);
    // Background uses 16:9 zoomed + scrolled transform
    auto tr_bg = bfe::compute_screen_transform(960, 544, disp, true);
    EXPECT_EQ(std::fabs(tr_bg.sx - 1.5f) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_bg.oy - (-96.0f)) < 0.1f, true);

    // AdvHideWindow: stand STILL stays 4:3 while background stays 16:9
    disp.scene_mode = bfe::SceneMode::AdvHideWindow;
    ui_started = false;
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(bg_v, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(stand_v, 3, true, disp, ui_started), false);

    // 2. GsState::submit_vu1_2d_strip converts tagged Z (pos[2] >= 128.0f) to negative sentinel z == -1.0f
    struct CaptureRenderer final : bfe::IRenderer {
        float last_z = 999.0f;
        const char* backend_name() const override { return "Capture"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        bool has_texture(uint64_t) const override { return true; }
        void draw_triangles(const bfe::GsVertex* verts, size_t count, uint64_t, bool, bool) override {
            if (verts && count > 0) last_z = verts[0].z;
        }
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };
    CaptureRenderer cap;
    bfe::GsState gs;
    gs.set_renderer(&cap);
    std::vector<uint8_t> vu_mem(16384, 0);
    // 3 vertices (no UV): pos(1q) + col(1q) each -> 6 qwords starting at xtop=0
    auto put_v = [&](int idx, float x, float y, float z) {
        float* p = reinterpret_cast<float*>(vu_mem.data() + idx * 32);
        p[0] = x; p[1] = y; p[2] = z; p[3] = 0.0f;
        uint32_t* c = reinterpret_cast<uint32_t*>(vu_mem.data() + idx * 32 + 16);
        c[0] = 128; c[1] = 128; c[2] = 128; c[3] = 128;
    };
    uint64_t gif_lo = 3ull | (1ull << 15) | (1ull << 46) | (3ull << 47) | (2ull << 60); // nloop=3, pre=1, prim=3(TRI), nreg=2
    uint64_t gif_hi = 0x41ull; // RGBAQ + XYZF2
    put_v(0, 10.0f, 10.0f, 0.65f);
    put_v(1, 50.0f, 10.0f, 0.65f);
    put_v(2, 50.0f, 50.0f, 0.65f);
    EXPECT_EQ(gs.submit_vu1_2d_strip(gif_lo, gif_hi, 0.0f, 0.0f, 3u, false, vu_mem.data(), 0u), true);
    EXPECT_EQ(cap.last_z >= 0.0f, true);
    put_v(0, 10.0f, 10.0f, 256.65f); // Stand Z-tag (+256.0f)
    put_v(1, 50.0f, 10.0f, 256.65f);
    put_v(2, 50.0f, 50.0f, 256.65f);
    EXPECT_EQ(gs.submit_vu1_2d_strip(gif_lo, gif_hi, 0.0f, 0.0f, 3u, false, vu_mem.data(), 0u), true);
    EXPECT_EQ(cap.last_z < 0.0f, true);

    // 3. ADV Event Battle (Plan A: always true widescreen even when ADV Display Mode is 4:3)
    bfe::AppUiController ui;
    ui.init("", "");
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);
    ui.set_scene_state(bfe::SceneMode::AdvNormal, false, true);
    const auto& ev_disp = ui.display_config();
    EXPECT_EQ(ev_disp.event_battle_active, true);
    EXPECT_EQ(std::fabs(ev_disp.battle_virt_w - bfe::kBattleWideVirtW) < 0.1f, true);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, ev_disp), false);

    ui_started = false;
    bfe::GsVertex tile_r[3] = { {740, 100, 0.0f}, {848, 100, 0.0f}, {848, 220, 0.0f} };
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(tile_r, 3, true, ev_disp, ui_started), true);
    auto tr_ev = bfe::compute_screen_transform(960, 544, ev_disp, true);
    EXPECT_EQ(std::fabs(tr_ev.sx - (960.0f / 848.0f)) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_ev.sy - (544.0f / 448.0f)) < 0.001f, true);
    EXPECT_EQ(std::fabs(tr_ev.ox) < 0.001f, true);
    // Message window & character stand over event battle stay 4:3 centered
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(stand_v, 3, true, ev_disp, ui_started), false);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(msg_v, 3, true, ev_disp, ui_started), false);
    auto tr_ev_ui = bfe::compute_screen_transform(960, 544, ev_disp, false);
    EXPECT_EQ(std::fabs(tr_ev_ui.ox - 117.333f) < 0.2f, true);

    // Event battle does not consume D-Pad Up/Down for 16:9 zoom scroll
    ui.toggle_adv_display_mode(); // WIDE_16_9
    ui.set_scene_state(bfe::SceneMode::AdvNormal, false, true);
    uint16_t pad_out = ui.process_pad_input(bfe::PS2_BTN_UP);
    EXPECT_EQ((pad_out & bfe::PS2_BTN_UP) != 0, true);
    EXPECT_EQ(std::fabs(ui.adv_scroll_y()) < 0.001f, true);

    // 4. hle_notify_event_battle_map_drawn expands 640x480 viewport immediately, leaves 304px preview untouched
    bfe::EeMemory mem;
    bfe::reset_scene_detector_state();
    constexpr uint32_t kMgr = 0x00500000u;
    constexpr uint32_t kVp  = 0x00501000u;
    mem.write32(0x00299c44u, 0u); // in_battle == 0
    mem.write32(0x00343420u, kMgr);
    mem.write32(kMgr + 56u, kVp);
    mem.write32(kVp + 16u, 640u);
    mem.write32(kVp + 20u, 304u); // Equipment preview height
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(bfe::hle_is_event_battle_active(), false);
    EXPECT_EQ(mem.read32(kVp + 16u), 640u);

    mem.write32(kVp + 20u, 480u); // Full event battle height
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(bfe::hle_is_event_battle_active(), true);
    EXPECT_EQ(mem.read32(kVp + 16u), bfe::kBattleWideVirtWU32);
    EXPECT_EQ(mem.read32(0x003AAD74u), 0x44540000u); // 848.0f
}

void test_empty_vsync_frame_preserves_display() {
    std::unique_ptr<bfe::IRenderer> ren(bfe::create_software_renderer());
    EXPECT_EQ(ren->init(960, 544, true), true);

    bfe::DisplayConfig disp{};
    disp.adv_mode = bfe::AdvDisplayMode::WIDE_16_9;
    disp.scene_mode = bfe::SceneMode::AdvNormal;
    bfe::AppConfig cfg{};
    cfg.adv_display_mode = bfe::AdvDisplayMode::WIDE_16_9;
    ren->set_display_config(disp, cfg);

    // Frame 1: Draw a bright green fullscreen quad
    ren->begin_frame();
    bfe::GsVertex quad[6] = {
        {0.0f, 0.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
        {640.0f, 0.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
        {640.0f, 448.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
        {0.0f, 0.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
        {640.0f, 448.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
        {0.0f, 448.0f, 0.5f, 0, 0, 1, 0, 200, 0, 255},
    };
    ren->draw_triangles(quad, 6, 0, false, false);
    ren->end_frame();

    // Frame 2: Empty VSync frame (0 draws, like ALLPAC load during stand expression change)
    ren->begin_frame();
    ren->end_frame();

    // Verify presented framebuffer was preserved (not cleared to black)
    const std::string png_path = "logs/test_empty_vsync_preserve.png";
    EXPECT_EQ(ren->save_png(png_path), true);
    int rw = 0, rh = 0;
    std::vector<uint32_t> rgba;
    EXPECT_EQ(bfe::read_rgba8_png(png_path, rw, rh, rgba), true);
    EXPECT_EQ(rw, 960);
    EXPECT_EQ(rh, 544);
    uint32_t center = rgba[static_cast<size_t>(272) * 960u + 480u];
    uint8_t g = static_cast<uint8_t>((center >> 8) & 0xFFu);
    EXPECT_EQ(g >= 180u, true);
    std::error_code ec;
    std::filesystem::remove(png_path, ec);
}

void test_battle_pause_filter_widescreen_expansion() {
    struct CaptureRenderer : bfe::IRenderer {
        std::vector<float> max_xs;
        const char* backend_name() const override { return "Capture"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        bool has_texture(uint64_t) const override { return true; }
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        void draw_triangles(const bfe::GsVertex* verts, size_t count, uint64_t, bool, bool) override {
            float mx = 0.0f;
            for (size_t i = 0; i < count; ++i) mx = std::max(mx, verts[i].x);
            max_xs.push_back(mx);
        }
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    CaptureRenderer ren;
    bfe::GsState gs;
    gs.set_renderer(&ren);
    gs.set_widescreen_width(bfe::kBattleWideVirtW); // 848.0f

    auto send_reg = [&](uint8_t reg, uint64_t val) {
        uint8_t pkt[32] = {};
        uint64_t tag_lo = 1ull | (1ull << 15) | (1ull << 60);
        uint64_t tag_hi = 0x0Eull;
        uint64_t d_hi = reg;
        std::memcpy(pkt + 0, &tag_lo, 8);
        std::memcpy(pkt + 8, &tag_hi, 8);
        std::memcpy(pkt + 16, &val, 8);
        std::memcpy(pkt + 24, &d_hi, 8);
        gs.process_gif_packet(pkt, sizeof(pkt));
    };

    // 1. Untextured fullscreen 640x448 PAUSE dim filter -> expanded to 848.0f
    send_reg(0x00, 6ull | (1ull << 6)); // SPRITE | ABE (untextured)
    send_reg(0x01, 0x40000000ull);
    send_reg(0x05, 0ull);
    send_reg(0x05, (static_cast<uint64_t>(640u << 4)) | (static_cast<uint64_t>(448u << 4) << 16));

    // 2. Untextured partial bar (0..640 x 400..448) -> NOT expanded
    send_reg(0x05, (static_cast<uint64_t>(400u << 4) << 16));
    send_reg(0x05, (static_cast<uint64_t>(640u << 4)) | (static_cast<uint64_t>(448u << 4) << 16));

    EXPECT_EQ(ren.max_xs.size(), 2u);
    EXPECT_EQ(ren.max_xs[0], 848.0f);
    EXPECT_EQ(ren.max_xs[1], 640.0f);
}

void test_battle_open_combat_centering() {
    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    bfe::HleConfig cfg;
    cfg.max_vsync = 0; // unlimited so hle_notify_vsync() does not exit(0) at default 10
    bfe::hle_init(cfg);

    // 1. Hook registration: 0x001a2210 is hooked; 0x001a0f28 is NOT hooked outside open-combat creation
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001a0f28u), false);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001a2210u), true);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001a0f28u), false);

    // 2. X shift for all 3 OPEN COMBAT sprites (+104px = (848 - 640) / 2, sign-extended to 64-bit GPR)
    ctx.set_s32(6, 0);    // Main banner [0..640] -> [104..744]
    bfe::hle_battle_open_combat_sprite(ctx);
    EXPECT_EQ(ctx.s32(6), 104);
    EXPECT_EQ(ctx.s64(6), 104ll);

    ctx.set_s32(6, 320);  // Upper scrolling text bar 320 -> 424
    bfe::hle_battle_open_combat_sprite(ctx);
    EXPECT_EQ(ctx.s32(6), 424);

    ctx.set_s32(6, -732); // Lower scrolling text bar -732 -> -628
    bfe::hle_battle_open_combat_sprite(ctx);
    EXPECT_EQ(ctx.s32(6), -628);
    EXPECT_EQ(ctx.s64(6), -628ll);

    // Clean up temporary sprite hook left by direct call
    bfe::register_hle_hook(0x001a0f28u, nullptr, "battle_open_combat_sprite");
}

void test_adv_logout_voice_message_centering() {
    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    bfe::HleConfig cfg;
    cfg.max_vsync = 0; // unlimited so hle_notify_vsync() does not exit(0) at default 10
    bfe::hle_init(cfg);

    // 1. Permanent hooks registered; temporary helper hooks are inactive outside draw/init
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00188090u), false);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00132ae8u), false);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0015ec28u), false);

    // 2. Bar rect expansion: x1=640 -> 848, other widths unchanged
    ctx.set_u32(7, 640u);
    bfe::hle_voice_msg_bar_rect(ctx);
    EXPECT_EQ(ctx.u32(7), 848u);

    ctx.set_u32(7, 320u);
    bfe::hle_voice_msg_bar_rect(ctx);
    EXPECT_EQ(ctx.u32(7), 320u);
    bfe::register_hle_hook(0x00188090u, nullptr, "voice_msg_bar_rect");

    // 3. Upper/lower hex accent ani X centering: 320 -> 424 (+104px)
    ctx.set_s32(6, 320);
    bfe::hle_voice_msg_ani_draw(ctx);
    EXPECT_EQ(ctx.s32(6), 424);
    EXPECT_EQ(ctx.s64(6), 424ll);
    bfe::register_hle_hook(0x00132ae8u, nullptr, "voice_msg_ani_draw");

    // 4. FlashLine init endpoint patch & restore (640 -> 848 during call, restored to 640 after)
    const uint32_t params = 0x00200000u;
    const uint32_t pts    = 0x00200100u;
    mem.write32(params + 88u, pts);
    mem.write32(pts + 0u,  0u);
    mem.write32(pts + 4u,  176u);
    mem.write32(pts + 8u,  640u);
    mem.write32(pts + 12u, 176u);
    mem.write32(pts + 16u, static_cast<uint32_t>(-1));
    ctx.set_u32(5, params);
    bfe::hle_voice_msg_flash_line_init(ctx);
    EXPECT_EQ(mem.read32(pts + 0u), 0u);
    EXPECT_EQ(mem.read32(pts + 8u), 640u);
    bfe::register_hle_hook(0x0015ec28u, nullptr, "voice_msg_flash_line_init");

    // 5. CVoiceMessage::Draw & CVoiceMessageControler::Draw preserve state and clean up hooks
    const uint32_t vm_obj = 0x00200200u;
    mem.write32(vm_obj + 12u, 224u);
    const uint32_t kTextXAddr = 0x003b5a84u;
    const uint32_t k220fBits  = 0x435c0000u; // 220.0f
    mem.write32(kTextXAddr, k220fBits);

    bfe::hle_set_battle_wide_active_for_test(true);
    ctx.set_u32(4, vm_obj);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0018a5c0u), true);
    EXPECT_EQ(mem.read32(vm_obj + 12u), 224u);

    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0018a920u), true);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0015ec28u), false);

    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0018af90u), true);
    EXPECT_EQ(mem.read32(kTextXAddr), k220fBits);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00188090u), false);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00132ae8u), false);

    // 6. Non-widescreen mode leaves everything untouched
    bfe::hle_set_battle_wide_active_for_test(false);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0018a5c0u), true);
    EXPECT_EQ(mem.read32(vm_obj + 12u), 224u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0018af90u), true);
    EXPECT_EQ(mem.read32(kTextXAddr), k220fBits);
}

void test_adv_rewind_and_backlog_jump() {
    // 1. AdvRewindManager ring buffer & bounds (max 100)
    bfe::AdvRewindManager mgr(4); // small bound for wrap test
    EXPECT_EQ(mgr.count(), 0u);
    EXPECT_EQ(mgr.can_rewind(), false);
    EXPECT_EQ(mgr.can_jump_to_backlog_index(0), false);

    auto make_snap = [](uint8_t tag, uint32_t vid, const char* txt) {
        bfe::AdvSnapshot s{};
        s.main_data.assign(bfe::adv_addr::kMainDataSize, tag);
        s.var_data.assign(bfe::adv_addr::kVarDataSize, static_cast<uint8_t>(tag + 10));
        s.bat_data.assign(bfe::adv_addr::kBatDataSize, static_cast<uint8_t>(tag + 20));
        s.backlog_voice_id = vid;
        s.backlog_text = txt;
        return s;
    };

    mgr.push_snapshot_for_test(make_snap(1, 101, "LINE1"));
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.can_rewind(), false);
    EXPECT_EQ(mgr.can_jump_to_backlog_index(0), true);
    EXPECT_EQ(mgr.can_jump_to_backlog_index(1), false);

    mgr.push_snapshot_for_test(make_snap(2, 102, "LINE2"));
    mgr.push_snapshot_for_test(make_snap(3, 103, "LINE3"));
    mgr.push_snapshot_for_test(make_snap(4, 104, "LINE4"));
    mgr.push_snapshot_for_test(make_snap(5, 105, "LINE5")); // drops LINE1
    EXPECT_EQ(mgr.count(), 4u);
    EXPECT_EQ(mgr.at(0).backlog_text == "LINE2", true);
    EXPECT_EQ(mgr.at(3).backlog_text == "LINE5", true);
    EXPECT_EQ(mgr.can_rewind(), true);
    EXPECT_EQ(mgr.can_jump_to_backlog_index(3), true);
    EXPECT_EQ(mgr.can_jump_to_backlog_index(4), false);

    // 2. Backlog selected index & choice detection from guest EE RAM
    bfe::EeMemory mem;
    constexpr uint32_t kMenuObj = 0x00300000u;
    constexpr uint32_t kBlogObj = 0x00310000u;
    constexpr uint32_t kItemObj = 0x00312000u;
    mem.write32(bfe::adv_addr::kMenuObjPtr, kMenuObj);
    mem.write16(kMenuObj + 34u, 7u); // backlog open
    mem.write32(bfe::adv_addr::kBacklogUiPtr, kBlogObj);
    mem.write16(kBlogObj + 1092u, 10u); // 10 entries
    mem.write32(kBlogObj + 1072u, kItemObj);
    mem.write16(kItemObj + 28u, 3u); // 3 lines back
    EXPECT_EQ(bfe::AdvRewindManager::get_selected_backlog_index(&mem), 3);

    mem.write16(kItemObj + 28u, 256u); // "BACK" button
    EXPECT_EQ(bfe::AdvRewindManager::get_selected_backlog_index(&mem), -1);

    // Choice prompt detection
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(bfe::adv_addr::kMainState, 0u);
    mem.write32(bfe::adv_addr::kSubState, 9u);
    EXPECT_EQ(bfe::AdvRewindManager::is_adv_choice_active(&mem), true);
    mem.write32(bfe::adv_addr::kSubState, 2u);
    mem.write32(bfe::adv_addr::kSelObjPtr, 0u);
    EXPECT_EQ(bfe::AdvRewindManager::is_adv_choice_active(&mem), false);
    mem.write32(bfe::adv_addr::kSelObjPtr, 0x00320000u);
    EXPECT_EQ(bfe::AdvRewindManager::is_adv_choice_active(&mem), true);
    mem.write32(0x00299c44u, 1u); // in_battle
    EXPECT_EQ(bfe::AdvRewindManager::is_adv_choice_active(&mem), false);
    mem.write32(0x00299c44u, 0u);

    // 3. restore_by_backlog_index writes slot 998 buffers, destroys existing message windows,
    //    clears skip/auto/menu, invokes loader & rebuilds backlog
    static uint32_t s_loaded_slot = 0;
    static std::vector<std::pair<uint32_t, std::string>> s_rebuilt_logs;
    static std::vector<std::pair<uint32_t, uint32_t>> s_destroyed_calls;
    s_loaded_slot = 0;
    s_rebuilt_logs.clear();
    s_destroyed_calls.clear();

    constexpr uint32_t kMockWinClose     = 0x00109010u;
    constexpr uint32_t kMockWinDestroy   = 0x00109020u;
    constexpr uint32_t kMockBoxClose     = 0x00109030u;
    constexpr uint32_t kMockMiniClose    = 0x00109040u;
    constexpr uint32_t kMockCursorClose  = 0x00109050u;

    constexpr uint32_t kWinObj     = 0x00820000u;
    constexpr uint32_t kWinVt      = 0x00820100u;
    constexpr uint32_t kBoxObj     = 0x00820200u;
    constexpr uint32_t kBoxVt      = 0x00820300u;
    constexpr uint32_t kMiniObj    = 0x00820400u;
    constexpr uint32_t kMiniVt     = 0x00820500u;
    constexpr uint32_t kCursorObj  = 0x00820600u;
    constexpr uint32_t kCursorVt   = 0x00820700u;

    mem.write32(kWinObj, kWinVt);
    mem.write32(kWinVt + 20u, kMockWinClose);
    mem.write32(kWinVt + 40u, kMockWinDestroy);
    mem.write32(bfe::adv_addr::kMsgWinArray, kWinObj);

    mem.write32(kBoxObj, kBoxVt);
    mem.write32(kBoxVt + 20u, kMockBoxClose);
    mem.write32(bfe::adv_addr::kMsgBoxArray, kBoxObj);

    mem.write32(kMiniObj, kMiniVt);
    mem.write32(kMiniVt + 20u, kMockMiniClose);
    mem.write32(bfe::adv_addr::kMiniCharArray, kMiniObj);

    mem.write32(kCursorObj, kCursorVt);
    mem.write32(kCursorVt + 20u, kMockCursorClose);
    mem.write32(bfe::adv_addr::kMsgCursorPtr, kCursorObj);

    auto mock_win_close    = [](bfe::CpuContext& c) { s_destroyed_calls.push_back({1u, c.u32(4)}); };
    auto mock_win_destroy  = [](bfe::CpuContext& c) { s_destroyed_calls.push_back({2u, c.u32(4)}); };
    auto mock_box_close    = [](bfe::CpuContext& c) { s_destroyed_calls.push_back({3u, c.u32(4)}); };
    auto mock_mini_close   = [](bfe::CpuContext& c) { s_destroyed_calls.push_back({4u, c.u32(4)}); };
    auto mock_cursor_close = [](bfe::CpuContext& c) { s_destroyed_calls.push_back({5u, c.u32(4)}); };
    bfe::register_hle_hook(kMockWinClose,    mock_win_close,    "mock_win_close");
    bfe::register_hle_hook(kMockWinDestroy,  mock_win_destroy,  "mock_win_destroy");
    bfe::register_hle_hook(kMockBoxClose,    mock_box_close,    "mock_box_close");
    bfe::register_hle_hook(kMockMiniClose,   mock_mini_close,   "mock_mini_close");
    bfe::register_hle_hook(kMockCursorClose, mock_cursor_close, "mock_cursor_close");

    auto mock_load = [](bfe::CpuContext& c) {
        s_loaded_slot = c.u32(4);
        c.mem->write32(bfe::adv_addr::kMainState, 8u);
    };
    auto mock_push = [](bfe::CpuContext& c) {
        uint32_t vid = c.u32(4);
        std::string txt = c.mem->read_cstr(c.u32(5), 1024u);
        s_rebuilt_logs.push_back({vid, txt});
    };
    bfe::register_hle_hook(bfe::adv_addr::kFuncLoadSlot, mock_load, "mock_load_slot");
    bfe::register_hle_hook(bfe::adv_addr::kFuncPushBacklog, mock_push, "mock_push_backlog");

    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;
    mem.write16(kMenuObj + 34u, 7u);
    mem.write8(bfe::adv_addr::kSkipToggleFlag, 1u);
    mem.write8(bfe::adv_addr::kAutoToggleFlag, 1u);

    // History is [LINE2(tag=2), LINE3(tag=3), LINE4(tag=4), LINE5(tag=5)].
    // Jump to backlog_idx = 2 -> LINE3 (pos=1).
    EXPECT_EQ(mgr.restore_by_backlog_index(ctx, 2), true);
    // Existing message window objects must be gracefully destroyed and pointer slots cleared
    EXPECT_EQ(s_destroyed_calls.size(), 5u);
    EXPECT_EQ(s_destroyed_calls[0].first, 5u); EXPECT_EQ(s_destroyed_calls[0].second, kCursorObj);
    EXPECT_EQ(s_destroyed_calls[1].first, 1u); EXPECT_EQ(s_destroyed_calls[1].second, kWinObj);
    EXPECT_EQ(s_destroyed_calls[2].first, 2u); EXPECT_EQ(s_destroyed_calls[2].second, kWinObj);
    EXPECT_EQ(s_destroyed_calls[3].first, 4u); EXPECT_EQ(s_destroyed_calls[3].second, kMiniObj);
    EXPECT_EQ(s_destroyed_calls[4].first, 3u); EXPECT_EQ(s_destroyed_calls[4].second, kBoxObj);
    EXPECT_EQ(mem.read32(bfe::adv_addr::kMsgWinArray), 0u);
    EXPECT_EQ(mem.read32(bfe::adv_addr::kMsgBoxArray), 0u);
    EXPECT_EQ(mem.read32(bfe::adv_addr::kMiniCharArray), 0u);
    EXPECT_EQ(mem.read32(bfe::adv_addr::kMsgCursorPtr), 0u);
    EXPECT_EQ(s_loaded_slot, 998u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSlot998Main), 3u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSlot998VarDst), 13u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSlot998BatDst), 23u);
    EXPECT_EQ(mem.read16(kMenuObj + 34u), 0u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipToggleFlag), 0u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kAutoToggleFlag), 0u);
    EXPECT_EQ(mem.read32(bfe::adv_addr::kSubState), 2u);
    // Rebuilt backlog has 0..target_pos-1 (only LINE2); LINE3 will be added by main_st==9
    EXPECT_EQ(s_rebuilt_logs.size(), 1u);
    EXPECT_EQ(s_rebuilt_logs[0].first, 102u);
    EXPECT_EQ(s_rebuilt_logs[0].second == "LINE2", true);
    // History truncated to [LINE2, LINE3] and next capture suppressed once
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.is_suppress_next_capture(), true);
    EXPECT_EQ(mgr.capture_from_guest(ctx, 103u, "LINE3"), false);
    EXPECT_EQ(mgr.is_suppress_next_capture(), false);
    EXPECT_EQ(mgr.count(), 2u);

    bfe::register_hle_hook(bfe::adv_addr::kFuncLoadSlot, nullptr, "mock_load_slot");
    bfe::register_hle_hook(bfe::adv_addr::kFuncPushBacklog, nullptr, "mock_push_backlog");
    bfe::register_hle_hook(kMockWinClose,    nullptr, "mock_win_close");
    bfe::register_hle_hook(kMockWinDestroy,  nullptr, "mock_win_destroy");
    bfe::register_hle_hook(kMockBoxClose,    nullptr, "mock_box_close");
    bfe::register_hle_hook(kMockMiniClose,   nullptr, "mock_mini_close");
    bfe::register_hle_hook(kMockCursorClose, nullptr, "mock_cursor_close");

    // 4. Jump confirmation dialog (DPAD + CIRCLE / CROSS) & OverlayUiCanvas::render_confirm
    bfe::AppUiController ui;
    ui.init("", "");
    ui.open_jump_confirm(5);
    EXPECT_EQ(ui.is_confirm_open(), true);
    EXPECT_EQ(ui.display_config().overlay.confirm_cursor, 0); // OK

    // While confirm dialog is open, game pad input is suppressed
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_RIGHT), 0u);
    EXPECT_EQ(ui.display_config().overlay.confirm_cursor, 1); // CANCEL
    EXPECT_EQ(ui.process_pad_input(0u), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CIRCLE), 0u); // Confirm CANCEL
    EXPECT_EQ(ui.is_confirm_open(), false);
    int out_idx = -99;
    EXPECT_EQ(ui.consume_confirm_result(&out_idx) == bfe::ConfirmResult::Cancelled, true);
    EXPECT_EQ(out_idx, -1);

    // Open again, move to CANCEL then back to OK, press CIRCLE -> Confirmed with idx=7
    ui.open_jump_confirm(7);
    ui.process_pad_input(0u);
    ui.process_pad_input(bfe::PS2_BTN_LEFT);
    EXPECT_EQ(ui.display_config().overlay.confirm_cursor, 1);
    ui.process_pad_input(0u);
    ui.process_pad_input(bfe::PS2_BTN_LEFT);
    EXPECT_EQ(ui.display_config().overlay.confirm_cursor, 0);
    ui.process_pad_input(0u);
    ui.process_pad_input(bfe::PS2_BTN_CIRCLE);
    EXPECT_EQ(ui.is_confirm_open(), false);
    EXPECT_EQ(ui.consume_confirm_result(&out_idx) == bfe::ConfirmResult::Confirmed, true);
    EXPECT_EQ(out_idx, 7);

    // Open again and cancel with CROSS
    ui.open_jump_confirm(2);
    ui.process_pad_input(0u);
    ui.process_pad_input(bfe::PS2_BTN_CROSS);
    EXPECT_EQ(ui.is_confirm_open(), false);
    EXPECT_EQ(ui.consume_confirm_result(&out_idx) == bfe::ConfirmResult::Cancelled, true);

    // Render confirmation dialog RGBA8
    ui.open_jump_confirm(3);
    std::vector<uint32_t> dlg_rgba;
    bfe::OverlayUiCanvas::render_confirm(ui.display_config().overlay, dlg_rgba);
    EXPECT_EQ(dlg_rgba.size(), static_cast<size_t>(bfe::OverlayUiCanvas::kConfirmW * bfe::OverlayUiCanvas::kConfirmH));
    EXPECT_EQ(dlg_rgba[0] != 0u, true);

    // 5. Scene detection continuity across main_st == 8 / 9 (rewind/jump restore transition)
    bfe::reset_scene_detector_state();
    mem.write32(bfe::adv_addr::kSelObjPtr, 0u);
    mem.write32(bfe::adv_addr::kModalObjPtr, 0u);
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(bfe::adv_addr::kMainState, 0u);
    mem.write32(bfe::adv_addr::kSubState, 2u);
    bfe::SceneMode sm = bfe::SceneMode::Other;
    bool bl = false;
    bfe::detect_game_scene(&mem, sm, bl);
    EXPECT_EQ(sm == bfe::SceneMode::AdvNormal, true);

    mem.write32(bfe::adv_addr::kMainState, 8u);
    bfe::detect_game_scene(&mem, sm, bl);
    EXPECT_EQ(sm == bfe::SceneMode::AdvNormal, true);

    mem.write32(bfe::adv_addr::kMainState, 9u);
    bfe::detect_game_scene(&mem, sm, bl);
    EXPECT_EQ(sm == bfe::SceneMode::AdvNormal, true);

    // 6. AdvHideWindow waits until CMessageWindow hide animation (state==4) finishes (state==5)
    mem.write32(bfe::adv_addr::kMainState, 5u);
    mem.write16(kMenuObj + 34u, 4u); // menu_st == 4 (VIEW SCREEN / hide window)
    mem.write32(bfe::adv_addr::kMsgWinArray, kWinObj);
    mem.write32(kWinObj + 60u, 4u);  // hiding animation in progress -> keep AdvNormal
    bfe::detect_game_scene(&mem, sm, bl);
    EXPECT_EQ(sm == bfe::SceneMode::AdvNormal, true);

    mem.write32(kWinObj + 60u, 5u);  // fully hidden -> switch to AdvHideWindow
    bfe::detect_game_scene(&mem, sm, bl);
    EXPECT_EQ(sm == bfe::SceneMode::AdvHideWindow, true);

    mem.write32(bfe::adv_addr::kMsgWinArray, 0u);
    bfe::reset_scene_detector_state();

    // 7. Seamless same-scene rewind detection, in-place restore (no func_0013b7b8 / no black fade),
    //    differential stand sync, and instant message window open (state 0 -> 1)
    {
        constexpr uint32_t kSaveObj    = 0x00850000u;
        constexpr uint32_t kSceneMgr   = 0x00860000u;
        constexpr uint32_t kScriptMgr  = 0x00861000u;
        constexpr uint32_t kBgObj      = 0x00862000u;
        constexpr uint32_t kStandKeep  = 0x00863000u;
        constexpr uint32_t kStandDrop  = 0x00863200u;
        constexpr uint32_t kStandVt    = 0x00863400u;
        constexpr uint32_t kNewWinObj  = 0x00864000u;
        constexpr uint32_t kNewWinVt   = 0x00864200u;
        constexpr uint32_t kMockStandDel = 0x00109100u;
        constexpr uint32_t kMockWinOpen  = 0x00109110u;

        mem.write32(bfe::adv_addr::kSaveObjPtr, kSaveObj);
        mem.write32(bfe::adv_addr::kSceneMgrPtr, kSceneMgr);
        mem.write32(bfe::adv_addr::kScriptMgrPtr, kScriptMgr);
        mem.write32(bfe::adv_addr::kBgObjPtr, kBgObj);
        mem.write32(kSaveObj + bfe::adv_addr::kSaveOffBgId, 641u);
        mem.write32(kSaveObj + bfe::adv_addr::kSaveOffBgSub, 0u);
        mem.write8(kSaveObj + bfe::adv_addr::kSaveOffFlag9044, 0u);
        mem.write8(kSaveObj + bfe::adv_addr::kSaveOffFlag9045, 0u);
        mem.write8(kSaveObj + bfe::adv_addr::kSaveOffFlag9046, 0u);
        mem.write16(kSaveObj + bfe::adv_addr::kSaveOffColor9050, 0u);
        std::memset(mem.main_ram() + kSaveObj + bfe::adv_addr::kSaveOffScriptName, 0, 32u);
        std::memcpy(mem.main_ram() + kSaveObj + bfe::adv_addr::kSaveOffScriptName, "jyosyo01.bin", 12u);

        auto make_scene_snap = [](int32_t bg_id, const char* scr, uint8_t f46, uint32_t vid, const char* txt) {
            bfe::AdvSnapshot s{};
            s.main_data.assign(bfe::adv_addr::kMainDataSize, 0u);
            s.var_data.assign(bfe::adv_addr::kVarDataSize, 0u);
            s.bat_data.assign(bfe::adv_addr::kBatDataSize, 0u);
            std::memcpy(s.main_data.data() + bfe::adv_addr::kMainOffBgId, &bg_id, sizeof(bg_id));
            std::memcpy(s.main_data.data() + bfe::adv_addr::kMainOffScriptName, scr, std::strlen(scr));
            s.main_data[bfe::adv_addr::kMainOffFlag9046] = f46;
            s.backlog_voice_id = vid;
            s.backlog_text = txt;
            return s;
        };

        auto same_snap = make_scene_snap(641, "jyosyo01.bin", 0u, 201u, "PREV_SAME");
        auto diff_bg   = make_scene_snap(642, "jyosyo01.bin", 0u, 202u, "DIFF_BG");
        auto diff_scr  = make_scene_snap(641, "jyosyo02.bin", 0u, 203u, "DIFF_SCR");
        auto diff_f46  = make_scene_snap(641, "jyosyo01.bin", 1u, 204u, "DIFF_F46");

        EXPECT_EQ(bfe::AdvRewindManager::can_seamless_restore(&mem, same_snap), true);
        EXPECT_EQ(bfe::AdvRewindManager::can_seamless_restore(&mem, diff_bg),   false);
        EXPECT_EQ(bfe::AdvRewindManager::can_seamless_restore(&mem, diff_scr),  false);
        EXPECT_EQ(bfe::AdvRewindManager::can_seamless_restore(&mem, diff_f46),  false);

        // Set up live stands: slot 0 stays identical (id=10), slot 1 disappears (id=20 -> -1)
        mem.write32(kSaveObj + bfe::adv_addr::kSaveOffStandIds + 0u, 10u);
        mem.write32(kSaveObj + bfe::adv_addr::kSaveOffStandIds + 4u, 20u);
        for (uint32_t i = 2; i < 5u; ++i) {
            mem.write32(kSaveObj + bfe::adv_addr::kSaveOffStandIds + i * 4u, static_cast<uint32_t>(-1));
        }
        mem.write32(kStandKeep, kStandVt);
        mem.write32(kStandDrop, kStandVt);
        mem.write32(kStandVt + 40u, kMockStandDel);
        mem.write32(bfe::adv_addr::kStandArray + 0u, kStandKeep);
        mem.write32(bfe::adv_addr::kStandArray + 4u, kStandDrop);

        static int s_full_load_calls = 0;
        static int s_stop_voice_calls = 0;
        static int s_bgm_calls = 0;
        static int s_win_open_cb = 0;
        static std::vector<uint32_t> s_deleted_stands;
        s_full_load_calls = 0;
        s_stop_voice_calls = 0;
        s_bgm_calls = 0;
        s_win_open_cb = 0;
        s_deleted_stands.clear();

        auto noop = [](bfe::CpuContext&) {};
        auto mock_full = [](bfe::CpuContext&) { ++s_full_load_calls; };
        auto mock_stop_v = [](bfe::CpuContext&) { ++s_stop_voice_calls; };
        auto mock_bgm = [](bfe::CpuContext&) { ++s_bgm_calls; };
        auto mock_deser = [](bfe::CpuContext& c) {
            // Simulate deserializing target save_obj: slot 0 stays 10, slot 1 becomes -1, bgm=5
            uint32_t so = c.u32(4);
            c.mem->write32(so + bfe::adv_addr::kSaveOffStandIds + 0u, 10u);
            c.mem->write32(so + bfe::adv_addr::kSaveOffStandIds + 4u, static_cast<uint32_t>(-1));
            c.mem->write32(so + bfe::adv_addr::kSaveOffBgmId, 5u);
        };
        auto mock_stand_del = [](bfe::CpuContext& c) { s_deleted_stands.push_back(c.u32(4)); };
        auto mock_win_open  = [](bfe::CpuContext&) { ++s_win_open_cb; };

        bfe::register_hle_hook(bfe::adv_addr::kFuncLoadSlot,    mock_full,      "t_load");
        bfe::register_hle_hook(bfe::adv_addr::kFuncStopVoice,   mock_stop_v,    "t_stopv");
        bfe::register_hle_hook(bfe::adv_addr::kFuncReadSlot998, noop,           "t_r998");
        bfe::register_hle_hook(bfe::adv_addr::kFuncDeserialize, mock_deser,     "t_deser");
        bfe::register_hle_hook(bfe::adv_addr::kFuncClearLog2,   noop,           "t_clr2");
        bfe::register_hle_hook(bfe::adv_addr::kFuncRestoreScr,  noop,           "t_rscr");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSyncBatLoad, noop,           "t_sbat");
        bfe::register_hle_hook(bfe::adv_addr::kFuncPlayBgm,     mock_bgm,       "t_bgm");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSetBatFlag1, noop,           "t_bf1");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSetBatFlag2, noop,           "t_bf2");
        bfe::register_hle_hook(bfe::adv_addr::kFuncQuickSave,   noop,           "t_qs");
        bfe::register_hle_hook(bfe::adv_addr::kFuncPushBacklog, noop,           "t_pb");
        bfe::register_hle_hook(kMockStandDel,                   mock_stand_del, "t_sdel");
        bfe::register_hle_hook(kMockWinOpen,                    mock_win_open,  "t_wopen");

        bfe::AdvRewindManager smgr(4);
        smgr.push_snapshot_for_test(same_snap);
        smgr.push_snapshot_for_test(make_scene_snap(641, "jyosyo01.bin", 0u, 205u, "CUR_SAME"));

        mem.write32(bfe::adv_addr::kMainState, 0u);
        mem.write32(kSceneMgr + 60u, 1u);
        EXPECT_EQ(smgr.restore_by_backlog_index(ctx, 1), true);
        EXPECT_EQ(smgr.last_restore_was_seamless(), true);
        EXPECT_EQ(s_full_load_calls, 0);                        // Native fade-to-black loader skipped!
        EXPECT_EQ(s_stop_voice_calls, 1);                       // Previous voice stopped
        EXPECT_EQ(s_bgm_calls, 1);                              // BGM synced (no-op if same)
        EXPECT_EQ(mem.read32(bfe::adv_addr::kMainState), 9u);   // Direct jump to main_st=9 (no main_st=8 fade)
        EXPECT_EQ(mem.read32(kSceneMgr + 60u), 0u);             // No 1-frame offscreen black swap
        EXPECT_EQ(mem.read32(bfe::adv_addr::kStandArray + 0u), kStandKeep); // Unchanged stand kept
        EXPECT_EQ(mem.read32(bfe::adv_addr::kStandArray + 4u), 0u);         // Removed stand cleared
        EXPECT_EQ(s_deleted_stands.size(), 1u);
        EXPECT_EQ(s_deleted_stands[0], kStandDrop);

        // Verify snap_open_windows_if_needed immediately completes state 0 -> 1 on newly created window
        mem.write32(kNewWinObj, kNewWinVt);
        mem.write32(kNewWinVt + 80u, kMockWinOpen);
        mem.write32(kNewWinObj + 52u, 0u);
        mem.write32(kNewWinObj + 56u, 8u);
        mem.write32(kNewWinObj + 60u, 0u);  // opening animation
        mem.write32(kNewWinObj + 64u, 36u); // full height target
        mem.write32(bfe::adv_addr::kMsgWinArray, kNewWinObj);
        smgr.snap_open_windows_if_needed(ctx);
        EXPECT_EQ(mem.read32(kNewWinObj + 56u), 0u);
        EXPECT_EQ(mem.read32(kNewWinObj + 52u), 36u);
        EXPECT_EQ(mem.read32(kNewWinObj + 60u), 1u);
        EXPECT_EQ(s_win_open_cb, 1);

        // Cleanup hooks & pointers
        mem.write32(bfe::adv_addr::kMsgWinArray, 0u);
        mem.write32(bfe::adv_addr::kStandArray + 0u, 0u);
        bfe::register_hle_hook(bfe::adv_addr::kFuncLoadSlot,    nullptr, "t_load");
        bfe::register_hle_hook(bfe::adv_addr::kFuncStopVoice,   nullptr, "t_stopv");
        bfe::register_hle_hook(bfe::adv_addr::kFuncReadSlot998, nullptr, "t_r998");
        bfe::register_hle_hook(bfe::adv_addr::kFuncDeserialize, nullptr, "t_deser");
        bfe::register_hle_hook(bfe::adv_addr::kFuncClearLog2,   nullptr, "t_clr2");
        bfe::register_hle_hook(bfe::adv_addr::kFuncRestoreScr,  nullptr, "t_rscr");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSyncBatLoad, nullptr, "t_sbat");
        bfe::register_hle_hook(bfe::adv_addr::kFuncPlayBgm,     nullptr, "t_bgm");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSetBatFlag1, nullptr, "t_bf1");
        bfe::register_hle_hook(bfe::adv_addr::kFuncSetBatFlag2, nullptr, "t_bf2");
        bfe::register_hle_hook(bfe::adv_addr::kFuncQuickSave,   nullptr, "t_qs");
        bfe::register_hle_hook(bfe::adv_addr::kFuncPushBacklog, nullptr, "t_pb");
        bfe::register_hle_hook(kMockStandDel,                   nullptr, "t_sdel");
        bfe::register_hle_hook(kMockWinOpen,                    nullptr, "t_wopen");
    }
}

void test_adv_voice_continue() {
    // 1. Pure caller-address decision helper
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(false, 0x0018550cu), false);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(false, 0x00185584u), false);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(false, 0x00186810u), false);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(true,  0x0018550cu), true);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(true,  0x00185584u), true);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(true,  0x00186810u), true);
    // Scene exit / load / battle / title (0x00138be0) and backlog close (0x00166274) must still stop
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(true,  0x00138be0u), false);
    EXPECT_EQ(bfe::hle_should_suppress_adv_voice_stop(true,  0x00166274u), false);

    // 2. End-to-end verification with AudioMixer + AppUiController + hle_adv_stop_voice
    auto make_minimal_adx = []() {
        std::vector<uint8_t> adx(40 + 18 * 4, 0);
        adx[0] = 0x80; adx[1] = 0x00;
        adx[2] = 0x00; adx[3] = 36;   // data_offset = 40
        adx[4] = 3;                   // ADX encoding
        adx[5] = 18;                  // block_size
        adx[6] = 4;                   // bitdepth
        adx[7] = 1;                   // mono
        // sample_rate = 24000 (0x00005DC0)
        adx[8] = 0x00; adx[9] = 0x00; adx[10] = 0x5D; adx[11] = 0xC0;
        // total_samples = 128 (4 blocks * 32)
        adx[12] = 0x00; adx[13] = 0x00; adx[14] = 0x00; adx[15] = 128;
        // hp_freq = 500
        adx[16] = 0x01; adx[17] = 0xF4;
        adx[18] = 3; // version 3
        return adx;
    };

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    bfe::AudioMixer audio;
    EXPECT_EQ(audio.init(false), true);

    bfe::AppUiController ui;
    ui.init("", "");

    bfe::HleConfig hcfg;
    hcfg.audio = &audio;
    hcfg.ui = &ui;
    bfe::hle_init(hcfg);

    constexpr uint32_t kVoiceHandle = 0x7F200010u;
    mem.write32(0x002590E8u, kVoiceHandle);

    auto adx_a = make_minimal_adx();
    EXPECT_EQ(audio.adxt_start_mem(kVoiceHandle, adx_a.data(), adx_a.size()), true);
    mem.write16(0x00515B60u, 2u);
    EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 3); // PLAYING

    // Voice continue ON: text-advance/clear callers must NOT stop the playing voice
    ui.mutable_config().voice_continue = true;
    for (uint32_t ra : { 0x00186810u, 0x0018550cu, 0x00185584u }) {
        ctx.set_u32(31, ra);
        bfe::hle_adv_stop_voice(ctx);
        EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 3);
        EXPECT_EQ(mem.read16(0x00515B60u), 2u);
    }

    // Starting the next voice replaces the current stream cleanly
    uint64_t plays_before = audio.stats().voice_plays;
    auto adx_b = make_minimal_adx();
    EXPECT_EQ(audio.adxt_start_mem(kVoiceHandle, adx_b.data(), adx_b.size()), true);
    EXPECT_EQ(audio.stats().voice_plays, plays_before + 1u);
    EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 3);

    // Scene exit (0x00138be0) must stop the voice even when voice_continue is ON
    ctx.set_u32(31, 0x00138be0u);
    bfe::hle_adv_stop_voice(ctx);
    EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 5); // PLAYEND / stopped
    EXPECT_EQ(mem.read16(0x00515B60u), 0u);

    // Backlog close (0x00166274) must also stop the voice even when voice_continue is ON
    EXPECT_EQ(audio.adxt_start_mem(kVoiceHandle, adx_a.data(), adx_a.size()), true);
    mem.write16(0x00515B60u, 2u);
    ctx.set_u32(31, 0x00166274u);
    bfe::hle_adv_stop_voice(ctx);
    EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 5);
    EXPECT_EQ(mem.read16(0x00515B60u), 0u);

    // Voice continue OFF: text-advance caller (0x00186810) stops the voice normally
    ui.mutable_config().voice_continue = false;
    EXPECT_EQ(audio.adxt_start_mem(kVoiceHandle, adx_a.data(), adx_a.size()), true);
    mem.write16(0x00515B60u, 2u);
    ctx.set_u32(31, 0x00186810u);
    bfe::hle_adv_stop_voice(ctx);
    EXPECT_EQ(audio.adxt_get_stat(kVoiceHandle), 5);
    EXPECT_EQ(mem.read16(0x00515B60u), 0u);

    // Clean up global HLE config pointers before stack objects go out of scope
    bfe::HleConfig empty_cfg;
    bfe::hle_init(empty_cfg);
    audio.shutdown();
}

void test_adv_face_dst_alpha_and_battle_bg_tag() {
    // 1. Verify battle background tile tag (pos[2] = 512.0f -> z = -2.0f) is distinct from
    //    ADV character stand tag (pos[2] = 256.0f -> z = -1.0f) and stays in the wide BG layer.
    struct CaptureRenderer final : bfe::IRenderer {
        float last_z = 999.0f;
        const char* backend_name() const override { return "Capture"; }
        bool init(int, int, bool) override { return true; }
        void shutdown() override {}
        void begin_frame() override {}
        void end_frame() override {}
        void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
        void set_scissor(int, int, int, int) override {}
        void set_blend(const bfe::GsBlendState&) override {}
        void set_alpha_test(const bfe::GsAlphaTestState&) override {}
        void set_depth_test(const bfe::GsDepthTestState&) override {}
        void upload_texture(uint64_t, int, int, const uint32_t*) override {}
        bool has_texture(uint64_t) const override { return true; }
        void draw_triangles(const bfe::GsVertex* verts, size_t count, uint64_t, bool, bool) override {
            if (verts && count > 0) last_z = verts[0].z;
        }
        bool save_png(const std::string&) override { return false; }
        bool pump_events() override { return true; }
    };

    CaptureRenderer cap;
    bfe::GsState gs;
    gs.set_renderer(&cap);
    std::vector<uint8_t> vu_mem(16384, 0);
    auto write_tri_z = [&](float z_in) {
        std::memset(vu_mem.data(), 0, 6 * 16);
        float p0[4] = { 10.0f, 10.0f, z_in, 0.0f };
        float p1[4] = { 50.0f, 10.0f, z_in, 0.0f };
        float p2[4] = { 50.0f, 50.0f, z_in, 0.0f };
        uint32_t col[4] = { 128, 128, 128, 128 };
        std::memcpy(vu_mem.data() + 0 * 16, p0, 16);
        std::memcpy(vu_mem.data() + 1 * 16, col, 16);
        std::memcpy(vu_mem.data() + 2 * 16, p1, 16);
        std::memcpy(vu_mem.data() + 3 * 16, col, 16);
        std::memcpy(vu_mem.data() + 4 * 16, p2, 16);
        std::memcpy(vu_mem.data() + 5 * 16, col, 16);
        // PACKED, nreg=2 (RGBAQ=1, XYZ2=5 -> 0x51), PRE=1, PRIM=3 (TRIANGLE)
        uint64_t tag_lo = 3ull | (1ull << 46) | (3ull << 47) | (2ull << 60);
        uint64_t tag_hi = 0x51ull;
        EXPECT_EQ(gs.submit_vu1_2d_strip(tag_lo, tag_hi, 0.0f, 0.0f, 3u, false, vu_mem.data(), 0u), true);
    };

    write_tri_z(256.0f);
    EXPECT_EQ(cap.last_z, -1.0f);
    write_tri_z(512.0f);
    EXPECT_EQ(cap.last_z, -2.0f);
    write_tri_z(0.0f);
    EXPECT_EQ(cap.last_z >= 0.0f, true);

    // Event-battle wide layer classification: z=-2.0f (battle BG) -> true, z=-1.0f (stand) -> false
    bfe::DisplayConfig disp{};
    disp.adv_mode = bfe::AdvDisplayMode::FIT_4_3;
    disp.scene_mode = bfe::SceneMode::AdvNormal;
    disp.event_battle_active = true;
    disp.battle_virt_w = bfe::kBattleWideVirtW;
    bool ui_started = false;
    bfe::GsVertex battle_bg_v[3] = { {0, 0, -2.0f}, {128, 0, -2.0f}, {128, 120, -2.0f} };
    bfe::GsVertex stand_v[3]     = { {180, 40, -1.0f}, {460, 40, -1.0f}, {460, 448, -1.0f} };
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(battle_bg_v, 3, true, disp, ui_started), true);
    EXPECT_EQ(bfe::is_adv_wide_bg_layer(stand_v, 3, true, disp, ui_started), false);

    // 2. Verify 2-pass ADV face/stand DST_ALPHA compositing on SoftwareRenderer:
    //    Pass 1: (0 - Cd) * As + Cd with mask alpha=128 in center and 0 on border -> fb.a = mask
    //    Pass 2: (Cs - 0) * Ad + Cd (c=1 DST_ALPHA) with bright white face texture everywhere ->
    //            border pixels MUST remain pure background blue with zero seam/border box!
    std::unique_ptr<bfe::IRenderer> sw(bfe::create_software_renderer());
    EXPECT_EQ(sw->init(640, 448, true), true);
    sw->begin_frame();
    sw->clear(20, 40, 200, 255); // Background blue

    std::vector<uint32_t> mask_px(16 * 16, 0x00000000u);
    std::vector<uint32_t> face_px(16 * 16, 0xFFFFFFFFu); // White everywhere (including border)
    for (int y = 4; y < 12; ++y) {
        for (int x = 4; x < 12; ++x) {
            mask_px[static_cast<size_t>(y) * 16u + static_cast<size_t>(x)] = 0xFF000000u; // alpha=255 in center
        }
    }
    sw->upload_texture(1001ull, 16, 16, mask_px.data());
    sw->upload_texture(1002ull, 16, 16, face_px.data());

    bfe::GsVertex quad[6] = {
        { 100.0f, 100.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0, 0, 0, 128 },
        { 116.0f, 100.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0, 0, 0, 128 },
        { 116.0f, 116.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0, 0, 0, 128 },
        { 100.0f, 100.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0, 0, 0, 128 },
        { 116.0f, 116.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0, 0, 0, 128 },
        { 100.0f, 116.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0, 0, 0, 128 },
    };
    // Pass 1: mask knockout a=0,b=1,c=0,d=1
    bfe::GsBlendState bl1{ true, 0, 1, 0, 1, 0 };
    sw->set_blend(bl1);
    sw->draw_triangles(quad, 6, 1001ull, true, true);

    // Pass 2: color DST_ALPHA add a=0,b=2,c=1,d=1
    for (int i = 0; i < 6; ++i) { quad[i].r = 128; quad[i].g = 128; quad[i].b = 128; quad[i].a = 128; }
    bfe::GsBlendState bl2{ true, 0, 2, 1, 1, 0 };
    sw->set_blend(bl2);
    sw->draw_triangles(quad, 6, 1002ull, true, true);
    sw->end_frame();

    const std::string png_path = "logs/dst_alpha_unit_test.png";
    EXPECT_EQ(sw->save_png(png_path), true);
    int rw = 0, rh = 0;
    std::vector<uint32_t> img;
    EXPECT_EQ(bfe::read_rgba8_png(png_path, rw, rh, img), true);
    EXPECT_EQ(rw, 640);
    EXPECT_EQ(rh, 448);
    // Border pixel (101, 102) inside quad (off diagonal) but outside mask: must stay pure background blue (20, 40, 200)
    uint32_t border_px = img[102u * 640u + 101u];
    EXPECT_EQ(border_px & 0xFFu, 20u);
    EXPECT_EQ((border_px >> 8) & 0xFFu, 40u);
    EXPECT_EQ((border_px >> 16) & 0xFFu, 200u);
    // Center pixel (107, 109) inside mask (off diagonal): must be pure white (255, 255, 255)
    uint32_t center_px = img[109u * 640u + 107u];
    EXPECT_EQ(center_px & 0xFFu, 255u);
    EXPECT_EQ((center_px >> 8) & 0xFFu, 255u);
    EXPECT_EQ((center_px >> 16) & 0xFFu, 255u);
    sw->shutdown();

    // 3. Verify battle floor tilemap scroll consensus (compute_battle_bg_scroll_delta):
    //    - Moving left (BG shifts right +11.32px) with right-edge tile clipped/resized
    //    - Moving down (BG shifts up -15.86px) with top-edge tile clipped/UV-changed
    //    - Zoom sequence (non-uniform scale) and camera cut (>96px jump) safely rejected
    {
        auto make_grid = [](float ox, float oy, float tile_w, float tile_h,
                            bool clip_right, bool clip_top) {
            std::vector<bfe::BattleBgQuad> q;
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 6; ++c) {
                    float x0 = ox + c * tile_w;
                    float y0 = oy + r * tile_h;
                    float w = tile_w, h = tile_h;
                    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                    if (clip_right && c == 5) {
                        w = tile_w * 0.6f;
                        u1 = 0.6f;
                    }
                    if (clip_top && r == 0) {
                        y0 += tile_h * 0.3f;
                        h = tile_h * 0.7f;
                        v0 = 0.3f;
                    }
                    q.push_back({ 0x5000ull + static_cast<uint64_t>((r * 6 + c) & 3),
                                  x0, y0, w, h, u0, v0, u1, v1 });
                }
            }
            return q;
        };

        auto prev_q = make_grid(0.0f, 0.0f, 145.0f, 145.0f, false, false);
        // Move left -> BG shifts right (+11.32, 0), right-edge tiles change size & UV
        auto cur_left = make_grid(11.32f, 0.0f, 145.0f, 145.0f, true, false);
        float dx = 0.0f, dy = 0.0f;
        size_t cv = 0, tv = 0;
        EXPECT_EQ(bfe::compute_battle_bg_scroll_delta(prev_q.data(), prev_q.size(),
                                                      cur_left.data(), cur_left.size(),
                                                      dx, dy, &cv, &tv), true);
        EXPECT_EQ(std::fabs(dx - 11.32f) < 0.01f, true);
        EXPECT_EQ(std::fabs(dy) < 0.01f, true);
        EXPECT_EQ(cv >= 18u, true);

        // Move down -> BG shifts up (0, -15.86), top-edge tiles change size & UV
        auto cur_down = make_grid(0.0f, -15.86f, 145.0f, 145.0f, false, true);
        EXPECT_EQ(bfe::compute_battle_bg_scroll_delta(prev_q.data(), prev_q.size(),
                                                      cur_down.data(), cur_down.size(),
                                                      dx, dy, &cv, &tv), true);
        EXPECT_EQ(std::fabs(dx) < 0.01f, true);
        EXPECT_EQ(std::fabs(dy - (-15.86f)) < 0.01f, true);
        EXPECT_EQ(cv >= 18u, true);

        // Zoom sequence (tile size changes) -> must safely decline
        auto cur_zoom = make_grid(5.0f, -5.0f, 160.0f, 160.0f, false, false);
        EXPECT_EQ(bfe::compute_battle_bg_scroll_delta(prev_q.data(), prev_q.size(),
                                                      cur_zoom.data(), cur_zoom.size(),
                                                      dx, dy, &cv, &tv), false);

        // Camera cut (>96px jump) -> must safely decline
        auto cur_cut = make_grid(200.0f, 150.0f, 145.0f, 145.0f, false, false);
        EXPECT_EQ(bfe::compute_battle_bg_scroll_delta(prev_q.data(), prev_q.size(),
                                                      cur_cut.data(), cur_cut.size(),
                                                      dx, dy, &cv, &tv), false);

        // Mixed map with many repeated 32x32 floor tiles + 3 unique 145x145 tiles scrolling +20px (> 32/2):
        // Repeated small tiles would vote -12px (nearest neighbor), so unique tiles must win with exact +20px.
        std::vector<bfe::BattleBgQuad> prev_mix, cur_mix;
        for (int c = 0; c < 12; ++c) {
            prev_mix.push_back({ 0x9001ull, c * 32.0f, 0.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f });
            cur_mix.push_back({ 0x9001ull, c * 32.0f + 20.0f, 0.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f });
        }
        for (int k = 0; k < 3; ++k) {
            prev_mix.push_back({ 0xA000ull + static_cast<uint64_t>(k),
                                 k * 145.0f, 128.0f, 145.0f, 145.0f, 0.0f, 0.0f, 1.0f, 1.0f });
            cur_mix.push_back({ 0xA000ull + static_cast<uint64_t>(k),
                                k * 145.0f + 20.0f, 128.0f, 145.0f, 145.0f, 0.0f, 0.0f, 1.0f, 1.0f });
        }
        EXPECT_EQ(bfe::compute_battle_bg_scroll_delta(prev_mix.data(), prev_mix.size(),
                                                      cur_mix.data(), cur_mix.size(),
                                                      dx, dy, &cv, &tv), true);
        EXPECT_EQ(std::fabs(dx - 20.0f) < 0.01f, true);
        EXPECT_EQ(std::fabs(dy) < 0.01f, true);
        EXPECT_EQ(cv, 3u);
    }

    // 4. Verify ADV stand/face fractional-tile UV clamping prevents sampling into unused 64x64 tile padding:
    //    H3D submits u=[0.5625..W+0.375], v=[0.375..H+0.1875] for a WxH remainder tile inside a 64x64 texture.
    //    Under half-pixel GPU linear filtering, u1=16.375/64 bleeds 37.5% from texel 16 (opaque mask padding).
    //    Clamping to (W-0.5)/64 and (H-0.5)/64 eliminates the vertical/horizontal dark border line while
    //    leaving full 64x64 tiles and non-stand draws untouched.
    {
        struct UvCaptureRenderer final : bfe::IRenderer {
            float max_u = 0.0f, max_v = 0.0f;
            float min_u = 999.0f, min_v = 999.0f;
            const char* backend_name() const override { return "UvCapture"; }
            bool init(int, int, bool) override { return true; }
            void shutdown() override {}
            void begin_frame() override {}
            void end_frame() override {}
            void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
            void set_scissor(int, int, int, int) override {}
            void set_blend(const bfe::GsBlendState&) override {}
            void set_alpha_test(const bfe::GsAlphaTestState&) override {}
            void set_depth_test(const bfe::GsDepthTestState&) override {}
            void upload_texture(uint64_t, int, int, const uint32_t*) override {}
            bool has_texture(uint64_t) const override { return true; }
            void draw_triangles(const bfe::GsVertex* verts, size_t count, uint64_t, bool, bool) override {
                max_u = 0.0f; max_v = 0.0f; min_u = 999.0f; min_v = 999.0f;
                for (size_t i = 0; i < count; ++i) {
                    if (verts[i].u > max_u) max_u = verts[i].u;
                    if (verts[i].v > max_v) max_v = verts[i].v;
                    if (verts[i].u < min_u) min_u = verts[i].u;
                    if (verts[i].v < min_v) min_v = verts[i].v;
                }
            }
            bool save_png(const std::string&) override { return false; }
            bool pump_events() override { return true; }
        };

        UvCaptureRenderer uv_cap;
        bfe::GsState gs_uv;
        gs_uv.set_renderer(&uv_cap);
        // Set TEX0_1: tbp0=0x1180, tbw=1, psm=PSMT4HH(0x2C), tw=6 (64), th=6 (64)
        uint64_t tex0_64x64 = 0x1180ull | (1ull << 14) | (0x2Cull << 20) | (6ull << 26) | (6ull << 30);
        // Write TEX0_1 via A+D GIF packet
        uint8_t reg_pkt[32]{};
        uint64_t reg_lo = 1ull | (1ull << 60); // nloop=1, nreg=1
        uint64_t reg_hi = 0x0Eull;             // A+D
        std::memcpy(reg_pkt + 0, &reg_lo, 8);
        std::memcpy(reg_pkt + 8, &reg_hi, 8);
        std::memcpy(reg_pkt + 16, &tex0_64x64, 8);
        uint64_t reg_addr = 0x06ull; // TEX0_1
        std::memcpy(reg_pkt + 24, &reg_addr, 8);
        gs_uv.process_gif_packet(reg_pkt, sizeof(reg_pkt));

        std::vector<uint8_t> vu(16384, 0);
        auto submit_quad = [&](float z_in, float u0_px, float u1_px, float v0_px, float v1_px) {
            std::memset(vu.data(), 0, 12 * 16);
            float pos[4][4] = {
                { 100.0f, 100.0f, z_in, 0.0f },
                { 116.0f, 100.0f, z_in, 0.0f },
                { 100.0f, 148.0f, z_in, 0.0f },
                { 116.0f, 148.0f, z_in, 0.0f },
            };
            float uv[4][4] = {
                { u0_px, v0_px, 0.0f, 0.0f },
                { u1_px, v0_px, 0.0f, 0.0f },
                { u0_px, v1_px, 0.0f, 0.0f },
                { u1_px, v1_px, 0.0f, 0.0f },
            };
            uint32_t col[4] = { 0, 0, 0, 127 };
            for (int i = 0; i < 4; ++i) {
                std::memcpy(vu.data() + (i * 3 + 0) * 16, pos[i], 16);
                std::memcpy(vu.data() + (i * 3 + 1) * 16, uv[i], 16);
                std::memcpy(vu.data() + (i * 3 + 2) * 16, col, 16);
            }
            // PACKED, nloop=4, PRE=1, PRIM=4 (TRIANGLE_STRIP) | TME(1<<4) | FST(1<<8), nreg=3 (0x531: RGBAQ, UV, XYZ2)
            uint64_t prim = 4ull | (1ull << 4) | (1ull << 8);
            uint64_t tag_lo = 4ull | (1ull << 46) | (prim << 47) | (3ull << 60);
            uint64_t tag_hi = 0x531ull;
            EXPECT_EQ(gs_uv.submit_vu1_2d_strip(tag_lo, tag_hi, 0.0f, 0.0f, 4u, true, vu.data(), 0u), true);
        };

        // Fractional face tile (GOND1-1_00: rem_w=16, rem_h=48) with stand tag (z=256.0f):
        submit_quad(256.0f, 0.5625f, 16.375f, 0.375f, 48.1875f);
        EXPECT_EQ(std::fabs(uv_cap.min_u * 64.0f - 0.5625f) < 0.01f, true);
        EXPECT_EQ(std::fabs(uv_cap.max_u * 64.0f - 15.5f) < 0.01f, true);
        EXPECT_EQ(std::fabs(uv_cap.max_v * 64.0f - 47.5f) < 0.01f, true);

        // Full 64x64 stand tile: must NOT be clamped (hardware CLAMP handles >= 1.0)
        submit_quad(256.0f, 0.5625f, 64.375f, 0.375f, 64.1875f);
        EXPECT_EQ(uv_cap.max_u * 64.0f > 64.0f, true);
        EXPECT_EQ(uv_cap.max_v * 64.0f > 64.0f, true);

        // Non-stand draw (z=0.0f): must NOT be modified
        submit_quad(0.0f, 0.5625f, 16.375f, 0.375f, 48.1875f);
        EXPECT_EQ(std::fabs(uv_cap.max_u * 64.0f - 16.375f) < 0.01f, true);
        EXPECT_EQ(std::fabs(uv_cap.max_v * 64.0f - 48.1875f) < 0.01f, true);
    }

    // 5. Verify L1 triggers native BACK LOG even during ADV event-battle scenes (ev_battle == true)
    //    and suppresses raw L1 from reaching game logic while keeping CROSS rewind disabled in event battles.
    {
        struct MockPadInput final : bfe::IInput {
            uint16_t buttons = 0;
            const char* backend_name() const override { return "MockPad"; }
            bool init() override { return true; }
            void shutdown() override {}
            void poll() override {}
            bfe::PadState get_pad(int) const override {
                bfe::PadState p{};
                p.buttons = buttons;
                return p;
            }
        };

        bfe::EeMemory mem;
        bfe::CpuContext ctx{};
        ctx.reset();
        ctx.mem = &mem;

        MockPadInput pad;
        bfe::AppUiController ui;
        ui.init("", "");
        bfe::HleConfig cfg{};
        cfg.input = &pad;
        cfg.ui = &ui;
        bfe::hle_init(cfg);
        bfe::reset_scene_detector_state();

        // Set up ADV Normal state + menu_obj with BACK LOG item (id=3, enabled=1)
        const uint32_t kMenuObj = 0x00180000u;
        const uint32_t kBtnObj  = 0x00180400u;
        mem.write32(0x00299c44u, 0u);          // in_battle = 0
        mem.write32(0x002e2908u, kMenuObj);    // menu_obj
        mem.write16(kMenuObj + 34u, 0u);       // menu_st = 0 (closed)
        mem.write32(kMenuObj + 140u, 1u);      // n_items = 1
        mem.write32(kMenuObj + 40u, kBtnObj);  // item[0]
        mem.write16(kBtnObj + 28u, 3u);        // id = 3 (BACK LOG)
        mem.write8(kBtnObj + 89u, 1u);         // enabled = 1
        mem.write32(0x002e2ba8u, 0u);          // main_st = 0
        mem.write32(0x002e2bacu, 2u);          // sub_st = 2 (ADV anchor)

        // Activate event-battle flag via hle_notify_event_battle_map_drawn
        const uint32_t kMgr = 0x00181000u;
        const uint32_t kVp  = 0x00181200u;
        mem.write32(0x00343420u, kMgr);
        mem.write32(kMgr + 56u, kVp);
        mem.write32(kVp + 20u, 480u);
        bfe::hle_notify_event_battle_map_drawn(&mem);
        EXPECT_EQ(bfe::hle_is_event_battle_active(), true);

        // Spy on func_0015d8a0 (ADV menu item trigger)
        static int s_backlog_calls = 0;
        static uint32_t s_cur_btn_at_call = 0;
        s_backlog_calls = 0;
        s_cur_btn_at_call = 0;
        bfe::register_hle_hook(0x0015d8a0u, [](bfe::CpuContext& c) {
            ++s_backlog_calls;
            uint32_t mobj = c.u32(4);
            s_cur_btn_at_call = c.mem->read32(mobj + 104u);
        }, "mock_adv_menu_trigger");

        const uint32_t kPadBuf = 0x00182000u;
        // Frame 1: no buttons pressed (establish baseline)
        pad.buttons = 0;
        ctx.set_u32(4, 0u);
        ctx.set_u32(5, 0u);
        ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true); // scePadRead

        // Frame 2: press L1 during event battle -> must invoke BACK LOG and suppress L1 in pad buffer
        pad.buttons = bfe::PS2_BTN_L1;
        ctx.set_u32(4, 0u);
        ctx.set_u32(5, 0u);
        ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);
        EXPECT_EQ(s_backlog_calls, 1);
        EXPECT_EQ(s_cur_btn_at_call, kBtnObj);
        uint16_t pad_raw = static_cast<uint16_t>(mem.read8(kPadBuf + 2u)) |
                           (static_cast<uint16_t>(mem.read8(kPadBuf + 3u)) << 8);
        uint16_t pad_pressed = static_cast<uint16_t>(~pad_raw);
        EXPECT_EQ((pad_pressed & bfe::PS2_BTN_L1) == 0u, true);

        // Frame 3: when backlog item is temporarily disabled (menu_st stays 0), holding L1 must still be suppressed
        mem.write16(kMenuObj + 34u, 0u);
        mem.write8(kBtnObj + 89u, 0u);
        ctx.set_u32(4, 0u);
        ctx.set_u32(5, 0u);
        ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);
        EXPECT_EQ(s_backlog_calls, 1);
        pad_raw = static_cast<uint16_t>(mem.read8(kPadBuf + 2u)) |
                  (static_cast<uint16_t>(mem.read8(kPadBuf + 3u)) << 8);
        pad_pressed = static_cast<uint16_t>(~pad_raw);
        EXPECT_EQ((pad_pressed & bfe::PS2_BTN_L1) == 0u, true);

        // Frame 4: press CROSS during event battle -> must NOT rewind, must play battle combo-limit error SE
        // (func_0012efe0(5, 0)), show toast, and suppress CROSS from reaching game logic.
        static int s_err_se_calls = 0;
        static uint32_t s_err_se_a0 = 0;
        static uint32_t s_err_se_a1 = 0;
        s_err_se_calls = 0;
        s_err_se_a0 = 0;
        s_err_se_a1 = 0;
        bfe::register_hle_hook(bfe::adv_addr::kFuncPlayBatSe, [](bfe::CpuContext& c) {
            ++s_err_se_calls;
            s_err_se_a0 = c.u32(4);
            s_err_se_a1 = c.u32(5);
        }, "mock_play_bat_se");

        pad.buttons = 0;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);

        pad.buttons = bfe::PS2_BTN_CROSS;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);
        EXPECT_EQ(s_err_se_calls, 1);
        EXPECT_EQ(s_err_se_a0, bfe::adv_addr::kBatSeComboLimit);
        EXPECT_EQ(s_err_se_a1, 0u);
        EXPECT_EQ(ui.display_config().overlay.toast_text == "NOT AVAILABLE IN EVENT BATTLE", true);
        pad_raw = static_cast<uint16_t>(mem.read8(kPadBuf + 2u)) |
                  (static_cast<uint16_t>(mem.read8(kPadBuf + 3u)) << 8);
        pad_pressed = static_cast<uint16_t>(~pad_raw);
        EXPECT_EQ((pad_pressed & bfe::PS2_BTN_CROSS) == 0u, true);

        // Frame 5-7: open backlog (menu_st=7 -> AdvModal) during event battle and run 3 VSyncs without
        // map draw -> g_event_battle_active must stay true while modal is open.
        const uint32_t kBlogObj  = 0x00183000u;
        const uint32_t kBlogItem = 0x00183800u;
        mem.write16(kMenuObj + 34u, 7u); // backlog open
        mem.write32(bfe::adv_addr::kBacklogUiPtr, kBlogObj);
        mem.write16(kBlogObj + 1092u, 4u);
        mem.write32(kBlogObj + 1072u, kBlogItem);
        mem.write16(kBlogItem + 28u, 1u);
        for (int f = 0; f < 3; ++f) {
            EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true); // sceGsSyncV
        }
        EXPECT_EQ(bfe::hle_is_event_battle_active(), true);

        // Press SQUARE in event-battle backlog -> must NOT open jump confirm, must play combo-limit SE & toast
        pad.buttons = 0;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);

        pad.buttons = bfe::PS2_BTN_SQUARE;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);
        EXPECT_EQ(ui.is_confirm_open(), false);
        EXPECT_EQ(s_err_se_calls, 2);
        EXPECT_EQ(s_err_se_a0, bfe::adv_addr::kBatSeComboLimit);
        EXPECT_EQ(s_err_se_a1, 0u);
        EXPECT_EQ(ui.display_config().overlay.toast_text == "NOT AVAILABLE IN EVENT BATTLE", true);
        pad_raw = static_cast<uint16_t>(mem.read8(kPadBuf + 2u)) |
                  (static_cast<uint16_t>(mem.read8(kPadBuf + 3u)) << 8);
        pad_pressed = static_cast<uint16_t>(~pad_raw);
        EXPECT_EQ((pad_pressed & bfe::PS2_BTN_SQUARE) == 0u, true);

        // Pure ADV (event battle cleared): CROSS with no history shows "NO PREVIOUS LINE" without error SE
        mem.write16(kMenuObj + 34u, 0u);
        mem.write32(bfe::adv_addr::kBacklogUiPtr, 0u);
        for (int f = 0; f < 2; ++f) {
            EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true); // 2 VSyncs without map draw clears flag
        }
        EXPECT_EQ(bfe::hle_is_event_battle_active(), false);

        pad.buttons = 0;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);

        pad.buttons = bfe::PS2_BTN_CROSS;
        ctx.set_u32(4, 0u); ctx.set_u32(5, 0u); ctx.set_u32(6, kPadBuf);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fd0f0u), true);
        EXPECT_EQ(s_err_se_calls, 2); // unchanged: no error SE in pure ADV
        EXPECT_EQ(ui.display_config().overlay.toast_text == "NO PREVIOUS LINE", true);

        bfe::register_hle_hook(bfe::adv_addr::kFuncPlayBatSe, nullptr, "mock_play_bat_se");
        bfe::register_hle_hook(0x0015d8a0u, nullptr, "mock_adv_menu_trigger");
        bfe::reset_scene_detector_state();
    }
}

void test_weapon_dev_chart_and_gotf_font() {
    // 1. Synthetic development table test (verifies DAG depth, remaining EXP/uses with 10->9->...->1 decay, state classification, navigation)
    std::vector<uint8_t> syn_tbl(static_cast<size_t>(bfe::kWeaponChartCount) * 24u, 0xFFu);
    auto set_prereq = [&](int wid, int slot, int32_t pid, int32_t req_base) {
        uint8_t* p = syn_tbl.data() + static_cast<size_t>(wid) * 24u + static_cast<size_t>(slot) * 8u;
        std::memcpy(p + 0, &pid, 4);
        std::memcpy(p + 4, &req_base, 4);
    };
    // w00 -> w01 (req 25+25=50 EXP) -> w02 (req 50+25=75 EXP)
    set_prereq(1, 0, 0, 25);
    set_prereq(2, 0, 1, 50);

    bfe::WeaponChartData chart;
    EXPECT_EQ(chart.load_from_dev_table(syn_tbl.data(), syn_tbl.size()), true);
    EXPECT_EQ(chart.weapon(1).num_prereqs, 1);
    EXPECT_EQ(chart.weapon(1).prereqs[0].prereq_id, 0);
    EXPECT_EQ(chart.weapon(1).prereqs[0].req_exp, 50);
    EXPECT_EQ(chart.weapon(0).children.size(), 1u);
    EXPECT_EQ(chart.weapon(0).children[0], 1);

    // Verify exact EXP decay simulation (func_001baa38: gain = max(1, 10 - use_count))
    // From 0 uses / 0 EXP:
    //   25 EXP: 10+9+8 = 27 -> 3 uses
    //   50 EXP: 10+9+8+7+6+5+4+3 = 52 -> 8 uses
    //   75 EXP: 9 uses -> 54 EXP, +21 uses at +1/use -> 30 uses
    //  100 EXP: 9 uses -> 54 EXP, +46 uses at +1/use -> 55 uses
    //  175 EXP: 9 uses -> 54 EXP, +121 uses at +1/use -> 130 uses
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(0, 0, 25), 3);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(0, 0, 50), 8);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(0, 0, 75), 30);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(0, 0, 100), 55);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(0, 0, 175), 130);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(10, 55, 75), 20);
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses_for_exp(8, 52, 50), 0);

    const auto& lay_all = chart.layout(bfe::WeaponChartTab::ALL);
    EXPECT_EQ(lay_all.nodes.size(), static_cast<size_t>(bfe::kWeaponChartCount));
    EXPECT_EQ(lay_all.find_node(0)->col, 0);
    EXPECT_EQ(lay_all.find_node(1)->col, 1);
    EXPECT_EQ(lay_all.find_node(2)->col, 2);

    // Runtime snapshot from EeMemory
    bfe::EeMemory mem;
    uint8_t* ram = mem.main_ram();
    // w00: owned, Lv2 (1), 4 uses -> 10+9+8+7 = 34 dev_exp
    ram[bfe::kWeaponStatusArrayAddr + 0 * 72 + 0] = 5;
    ram[bfe::kWeaponStatusArrayAddr + 0 * 72 + 1] = 1;
    int32_t u0_cnt = 4;
    int32_t u0_exp = 34;
    std::memcpy(ram + bfe::kWeaponStatusArrayAddr + 0 * 72 + 4, &u0_cnt, 4);
    std::memcpy(ram + bfe::kWeaponStatusArrayAddr + 0 * 72 + 8, &u0_exp, 4);
    // w01: available (raw state 2)
    ram[bfe::kWeaponStatusArrayAddr + 1 * 72 + 0] = 2;
    // w02: developing via dev manager pointer
    uint32_t fake_mgr = 0x00400000u;
    std::memcpy(ram + bfe::kWeaponDevMgrPtrAddr, &fake_mgr, 4);
    int32_t dev_w2 = 2 * 3;
    std::memcpy(ram + fake_mgr + 10076u, &dev_w2, 4);

    bfe::WeaponChartSnapshot snap;
    chart.read_runtime_snapshot(&mem, snap);
    EXPECT_EQ(snap.status[0].state == bfe::WeaponDevState::Owned, true);
    EXPECT_EQ(snap.status[0].level, 1);
    EXPECT_EQ(snap.status[0].use_count, 4);
    EXPECT_EQ(snap.status[0].dev_exp, 34);
    EXPECT_EQ(snap.status[1].state == bfe::WeaponDevState::Available, true);
    EXPECT_EQ(snap.status[2].state == bfe::WeaponDevState::Developing, true);
    EXPECT_EQ(bfe::WeaponChartData::remaining_exp(chart.weapon(1).prereqs[0], snap), 16); // 50 - 34
    // Next uses from u=4: +6 (40), +5 (45), +4 (49), +3 (52 >= 50) -> 4 uses
    EXPECT_EQ(bfe::WeaponChartData::remaining_uses(chart.weapon(1).prereqs[0], snap), 4);
    EXPECT_EQ(chart.navigate(bfe::WeaponChartTab::ALL, 0, 1, 0), 1);
    EXPECT_EQ(chart.navigate(bfe::WeaponChartTab::ALL, 1, 1, 0), 2);
    EXPECT_EQ(chart.navigate(bfe::WeaponChartTab::ALL, 2, -1, 0), 1);

    // 2. Real disc assets test (if assets/disc is present): verify GOTF.MRG, TOORU.WAZ, and preview PNG
    if (std::filesystem::exists("assets/disc/SLPM_659.04") && std::filesystem::exists("assets/disc/GOTF.MRG")) {
        bfe::DiscFs disc;
        EXPECT_EQ(disc.mount("assets/disc"), true);
        bfe::EeMemory real_mem;
        uint32_t entry = 0;
        EXPECT_EQ(real_mem.load_elf("assets/disc/SLPM_659.04", &entry), true);

        bfe::GotfSmallFont font;
        EXPECT_EQ(font.load(&disc, &real_mem), true);
        EXPECT_EQ(font.is_loaded(), true);

        bfe::WeaponChartData real_chart;
        EXPECT_EQ(real_chart.load_from_disc_and_memory(&disc, &real_mem), true);
        // Verify real development relationships from SLPM_659.04
        EXPECT_EQ(real_chart.weapon(3).num_prereqs, 1);
        EXPECT_EQ(real_chart.weapon(3).prereqs[0].prereq_id, 2);
        EXPECT_EQ(real_chart.weapon(3).prereqs[0].req_exp, 50);
        EXPECT_EQ(real_chart.weapon(31).num_prereqs, 3); // Energy Field has 3 prereqs

        // Populate realistic mid-game weapon states into real_mem for visual preview
        uint8_t* rram = real_mem.main_ram();
        auto set_wstat = [&](int id, uint8_t st, uint8_t lv, int32_t use_cnt, int32_t dev_exp) {
            uint8_t* slot = rram + bfe::kWeaponStatusArrayAddr + static_cast<size_t>(id) * 72u;
            slot[0] = st;
            slot[1] = lv;
            std::memcpy(slot + 4, &use_cnt, 4);
            std::memcpy(slot + 8, &dev_exp, 4);
        };
        const int initial_ids[] = { 0, 1, 2, 4, 17, 23, 26, 32, 33, 34, 45, 56 };
        for (int id : initial_ids) {
            set_wstat(id, 5, 1, 4, 34); // Owned, Lv2, 4 uses -> 34 EXP
        }
        // w02 (Arm Upper) = 8 uses / 52 EXP -> w03 (Boost Upper) Available
        set_wstat(2, 5, 1, 8, 52);
        rram[bfe::kWeaponStatusArrayAddr + 3u * 72u + 0] = 2; // Available
        // w04 (Low Kick) = 15 uses / 60 EXP -> w06 (Jumping Knee) Owned, 5 uses / 40 EXP
        set_wstat(4, 5, 1, 15, 60);
        set_wstat(6, 5, 0, 5, 40);
        // w23 (Gatling Rod) = 30 uses / 75 EXP -> w07 (Side Step Kick) Owned, 8 uses / 52 EXP
        set_wstat(23, 5, 1, 30, 75);
        set_wstat(7, 5, 0, 8, 52);

        bfe::OverlayMenuState ov{};
        ov.chart_open = true;
        ov.chart_tab = static_cast<int>(bfe::WeaponChartTab::MELEE);
        ov.chart_selected_id = 8; // Boost Kick (requires w07 >= 75 EXP, w06 >= 75 EXP)
        real_chart.read_runtime_snapshot(&real_mem, ov.chart_snapshot);

        std::vector<uint32_t> rgba;
        bfe::OverlayUiCanvas::render_weapon_chart(ov, real_chart, font, rgba);
        EXPECT_EQ(rgba.size(), static_cast<size_t>(bfe::OverlayUiCanvas::kChartW * bfe::OverlayUiCanvas::kChartH));
        EXPECT_EQ(bfe::write_rgba8_png("logs/weapon_chart_preview.png",
                                       bfe::OverlayUiCanvas::kChartW,
                                       bfe::OverlayUiCanvas::kChartH,
                                       reinterpret_cast<const uint8_t*>(rgba.data())), true);
    }
}

void test_adv_cross_route_read_skip() {
    // 1. Normalization: strips ASCII @v/@f tags without breaking Shift-JIS 2-byte chars (e.g. 0x81 0x40 full-width space)
    {
        const std::string raw1 = "@v541002@f1A0301\x81\x40Test dialogue line A";
        const std::string raw2 = "@v657002@f1A0326\x81\x40Test dialogue line A";
        const std::string n1 = bfe::AdvReadTextManager::normalize_dialogue_text(raw1);
        const std::string n2 = bfe::AdvReadTextManager::normalize_dialogue_text(raw2);
        EXPECT_EQ(n1 == n2, true);
        EXPECT_EQ(n1 == std::string("\x81\x40Test dialogue line A"), true);
        // Unknown @ tag (e.g. ruby @r) stays intact
        const std::string raw_ruby = "@v100001@rAB@CD@EF";
        EXPECT_EQ(bfe::AdvReadTextManager::normalize_dialogue_text(raw_ruby) == "@rAB@CD@EF", true);
    }

    // 2. Hybrid matching: normal line matches across routes; short line only matches after read line + pair hit
    {
        bfe::AdvReadTextManager mgr;
        mgr.reset();

        const std::string long_a_r1 = "@v100001@f1A0101Long dialogue line shared across routes.";
        const std::string long_a_r2 = "@v900001@f1A0202Long dialogue line shared across routes.";
        const std::string short_ok  = "OK...";
        const std::string unseen_long = "@v100005Totally new unseen line in route 2.";

        // Route 1 reads long_a -> short_ok (native_read=false initially, recorded into DB)
        auto r1 = mgr.on_dialogue_shown(0, long_a_r1, 10, 1, false, true, true);
        EXPECT_EQ(r1.effective_read, false);
        EXPECT_EQ(r1.is_short, false);
        auto r2 = mgr.on_dialogue_shown(0, short_ok, 10, 2, false, true, true);
        EXPECT_EQ(r2.effective_read, false);
        EXPECT_EQ(r2.is_short, true);

        // Route 2 starts a brand-new unseen scene containing the same short line -> MUST NOT skip
        mgr.on_scene_reset();
        auto u1 = mgr.on_dialogue_shown(0, unseen_long, 20, 1, false, true, true);
        EXPECT_EQ(u1.effective_read, false);
        auto u2 = mgr.on_dialogue_shown(0, short_ok, 20, 2, false, true, true);
        EXPECT_EQ(u2.cross_read, false);
        EXPECT_EQ(u2.effective_read, false);

        // Route 2 reaches the shared scene (different @v/@f tags) -> long_a then short_ok BOTH match
        mgr.on_scene_reset();
        auto c1 = mgr.on_dialogue_shown(0, long_a_r2, 21, 1, false, true, true);
        EXPECT_EQ(c1.cross_read, true);
        EXPECT_EQ(c1.effective_read, true);
        auto c2 = mgr.on_dialogue_shown(0, short_ok, 21, 2, false, true, true);
        EXPECT_EQ(c2.cross_read, true);
        EXPECT_EQ(c2.effective_read, true);

        // Unseen line right after a read line -> MUST NOT skip
        auto c3 = mgr.on_dialogue_shown(0, "@v999999Fresh branch dialogue line here.", 21, 3, false, true, true);
        EXPECT_EQ(c3.effective_read, false);

        // Persistence roundtrip
        const std::string db_path = "logs/test_read_texts.dat";
        std::error_code ec;
        std::filesystem::remove(db_path, ec);
        EXPECT_EQ(mgr.save(db_path), true);

        bfe::AdvReadTextManager loaded;
        loaded.init(db_path);
        EXPECT_EQ(loaded.line_count(), mgr.line_count());
        EXPECT_EQ(loaded.pair_count(), mgr.pair_count());
        auto l1 = loaded.on_dialogue_shown(0, long_a_r2, 30, 1, false, true, false);
        EXPECT_EQ(l1.cross_read, true);
        auto l2 = loaded.on_dialogue_shown(0, short_ok, 30, 2, false, true, false);
        EXPECT_EQ(l2.cross_read, true);
        // When cross_route_enabled is false, cross_read does NOT turn effective_read on
        auto l3 = loaded.on_dialogue_shown(0, long_a_r2, 31, 1, false, false, false);
        EXPECT_EQ(l3.effective_read, false);
        std::filesystem::remove(db_path, ec);
    }

    // 3. Synthetic bytecode importer honors max_cmd_limit
    {
        std::vector<uint8_t> code;
        auto push_op = [&](uint16_t op, uint32_t param) {
            code.push_back(static_cast<uint8_t>(op & 0xFF));
            code.push_back(static_cast<uint8_t>((op >> 8) & 0xFF));
            for (int i = 0; i < 4; ++i) {
                code.push_back(static_cast<uint8_t>((param >> (i * 8)) & 0xFF));
            }
        };
        auto push_str = [&](const std::string& s) {
            uint32_t len = static_cast<uint32_t>(s.size() + 1);
            push_op(11, len);
            code.insert(code.end(), s.begin(), s.end());
            code.push_back(0);
        };
        // cmd 1: text line 1 (cmd_idx=1 < max_cmd_limit=2 -> imported)
        push_op(12, 0); push_op(12, 1); push_str("@v100001Synthetic imported line number one.");
        push_op(1024 + 83, 3); push_op(8, 0xFFFFFFFFu);
        // cmd 2: text line 2 (cmd_idx=2 == max_cmd_limit=2 -> strictly less fails, must NOT be imported)
        push_op(12, 0); push_op(12, 1); push_str("@v200002Synthetic excluded line number two.");
        push_op(1024 + 83, 3); push_op(8, 0xFFFFFFFFu);

        bfe::AdvReadTextManager mgr;
        size_t added = mgr.import_scenario_bytecode(code.data(), code.size(), 2);
        EXPECT_EQ(added, 1u);
        EXPECT_EQ(mgr.on_dialogue_shown(1, "Synthetic imported line number one.", 5, 1, false, true, false).cross_read, true);
        EXPECT_EQ(mgr.on_dialogue_shown(1, "Synthetic excluded line number two.", 5, 2, false, true, false).cross_read, false);
    }

    // 4. HLE integration: skip-stop on unread text + non-polluting temporary override
    {
        bfe::EeMemory mem;
        bfe::AppUiController ui;
        bfe::TouchController touch;
        const std::string tmp_cfg = "logs/test_cross_skip_cfg.ini";
        const std::string tmp_db  = "logs/test_cross_skip_saves/read_texts.dat";
        std::error_code ec;
        std::filesystem::remove_all("logs/test_cross_skip_saves", ec);
        ui.init(tmp_cfg, "assets/wallpaper.png");
        ui.set_scene_state(bfe::SceneMode::AdvNormal, false);

        bfe::HleConfig hcfg;
        hcfg.save_root = "logs/test_cross_skip_saves";
        hcfg.ui = &ui;
        hcfg.touch = &touch;
        bfe::hle_init(hcfg);

        bfe::CpuContext ctx;
        ctx.mem = &mem;
        constexpr uint32_t kSaveObj = 0x00400000u;
        constexpr uint32_t kStrAddr = 0x00410000u;
        mem.write32(bfe::adv_addr::kSaveObjPtr, kSaveObj);
        mem.write32(bfe::adv_addr::kMainState, 0u);
        mem.write16(bfe::adv_read_addr::kSysSkipAllConfig, 1u); // Read-only skip mode

        // Record line on scenario 10
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffScenarioId, 10u);
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 3u);
        mem.write16(bfe::adv_read_addr::kSysReadMaxArray + 10u * 2u, 0u);
        const char* shared_msg = "@v100001Shared dialogue line for HLE test.";
        for (size_t i = 0; shared_msg[i]; ++i) mem.write8(kStrAddr + static_cast<uint32_t>(i), static_cast<uint8_t>(shared_msg[i]));
        mem.write8(kStrAddr + static_cast<uint32_t>(std::strlen(shared_msg)), 0u);
        ctx.set_u32(4, 2u);
        ctx.set_u32(5, kStrAddr);
        bfe::hle_adv_push_backlog(ctx);

        // Start skip mode across UI, touch, and game flags; hit unread line on scenario 20 -> all cancelled
        ui.set_adv_skip_active(true);
        touch.set_skip_active(true);
        mem.write8(bfe::adv_addr::kSkipToggleFlag, 1u);
        mem.write8(0x002e2bc1u, 1u);
        mem.write8(bfe::adv_addr::kSkipHoldFlag, 1u);
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffScenarioId, 20u);
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 5u);
        const char* unread_msg = "@v200001Completely unread dialogue line here.";
        for (size_t i = 0; unread_msg[i]; ++i) mem.write8(kStrAddr + static_cast<uint32_t>(i), static_cast<uint8_t>(unread_msg[i]));
        mem.write8(kStrAddr + static_cast<uint32_t>(std::strlen(unread_msg)), 0u);
        ctx.set_u32(4, 2u);
        ctx.set_u32(5, kStrAddr);
        bfe::hle_adv_push_backlog(ctx);
        EXPECT_EQ(ui.is_adv_skip_active(), false);
        EXPECT_EQ(touch.is_skip_active(), false);
        EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipToggleFlag), 0u);
        EXPECT_EQ(mem.read8(0x002e2bc1u), 0u);
        EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipHoldFlag), 0u);

        // Now hit shared line on scenario 20 (with different @v tag) while skip is active -> stays active, override arms
        ui.set_adv_skip_active(true);
        mem.write8(bfe::adv_addr::kSkipToggleFlag, 1u);
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 6u);
        mem.write16(bfe::adv_read_addr::kSysReadMaxArray + 20u * 2u, 2u);
        const char* shared_msg_r2 = "@v900099Shared dialogue line for HLE test.";
        for (size_t i = 0; shared_msg_r2[i]; ++i) mem.write8(kStrAddr + static_cast<uint32_t>(i), static_cast<uint8_t>(shared_msg_r2[i]));
        mem.write8(kStrAddr + static_cast<uint32_t>(std::strlen(shared_msg_r2)), 0u);
        ctx.set_u32(4, 2u);
        ctx.set_u32(5, kStrAddr);
        bfe::hle_adv_push_backlog(ctx);
        EXPECT_EQ(ui.is_adv_skip_active(), true);
        EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipToggleFlag), 1u);
        EXPECT_EQ(bfe::hle_adv_read_text_manager().should_override_native_read(&mem, true), true);

        // System save max_cmd_index stays intact (2) after hle_adv_msg_win_draw
        bfe::hle_adv_msg_win_draw(ctx);
        EXPECT_EQ(mem.read16(bfe::adv_read_addr::kSysReadMaxArray + 20u * 2u), 2u);

        std::filesystem::remove_all("logs/test_cross_skip_saves", ec);
        std::filesystem::remove(tmp_cfg, ec);
    }

    // 5. Real disc automatic import & regression test: active playing scenario must NOT be pre-imported
    {
        bfe::DiscFs disc;
        if (disc.mount("assets/disc")) {
            bfe::EeMemory mem;
            // Mark scenario 164 (AYANE01.BIN) read up to cmd 50
            mem.write16(bfe::adv_read_addr::kSysReadMaxArray + 164u * 2u, 50u);
            bfe::AdvReadTextManager mgr;
            mgr.reset();
            // When sid 164 is excluded (currently playing), 0 lines are pre-imported from it
            EXPECT_EQ(mgr.sync_from_system_save(&mem, &disc, 164u), 0u);
            EXPECT_EQ(mgr.line_count(), 0u);
            // When not excluded (e.g. title screen / system save load), cmd_idx < 50 lines are imported
            size_t added = mgr.sync_from_system_save(&mem, &disc);
            EXPECT_EQ(added >= 10u, true);
            EXPECT_EQ(mgr.synced_max_cmd(164), 50);
            // Calling again with unchanged system array is a fast O(1) no-op
            EXPECT_EQ(mgr.sync_from_system_save(&mem, &disc), 0u);
            std::printf("    (imported %lu real-disc lines from sid 164)\n",
                        static_cast<unsigned long>(added));
        }
    }
}

void test_boot_logo_skip_fast_save_and_dive_wide() {
    bfe::EeMemory mem;
    bfe::reset_scene_detector_state();

    // 1. Boot company logo skip (1 logo per CIRCLE/CROSS press)
    constexpr uint32_t kLogoStateAddr   = 0x005194C8u;
    constexpr uint32_t kLogoWhiteBgAddr = 0x005194CAu;
    constexpr uint32_t kLogoAlphaAddr   = 0x005194D0u;

    // Non-logo states (1=boot delay, 2=MC check, 34=done) must never be skipped
    mem.write16(kLogoStateAddr, 1u);
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_CIRCLE), false);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 1u);
    mem.write16(kLogoStateAddr, 34u);
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_CROSS), false);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 34u);

    // Logo 1 (CRI ADX, states 7..9): non-CIRCLE/CROSS ignored; CIRCLE jumps to state 9 fade-out end + white_bg=1
    mem.write16(kLogoStateAddr, 7u);
    mem.write16(kLogoWhiteBgAddr, 0u);
    mem.write32(kLogoAlphaAddr, 0x3F800000u); // 1.0f
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_START), false);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 7u);
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_CIRCLE), true);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 9u);
    EXPECT_EQ(mem.read16(kLogoWhiteBgAddr), 1u);
    EXPECT_EQ(mem.read32(kLogoAlphaAddr), 0u);

    // Logo 2 (Alchemist, states 10..12): CROSS jumps to state 12 fade-out end (keeps white_bg=1)
    mem.write16(kLogoStateAddr, 10u);
    mem.write32(kLogoAlphaAddr, 0x3F000000u); // 0.5f
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_CROSS), true);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 12u);
    EXPECT_EQ(mem.read16(kLogoWhiteBgAddr), 1u);
    EXPECT_EQ(mem.read32(kLogoAlphaAddr), 0u);

    // Logo 3 (GIGA, states 13..15): CIRCLE jumps to state 15 fade-out end + white_bg=0
    mem.write16(kLogoStateAddr, 14u);
    mem.write32(kLogoAlphaAddr, 0x3F800000u); // 1.0f
    EXPECT_EQ(bfe::hle_try_skip_boot_logo_state(&mem, bfe::PS2_BTN_CIRCLE), true);
    EXPECT_EQ(mem.read16(kLogoStateAddr), 15u);
    EXPECT_EQ(mem.read16(kLogoWhiteBgAddr), 0u);
    EXPECT_EQ(mem.read32(kLogoAlphaAddr), 0u);

    // 2. Save screen 2x detection (CSaveMenuControler @ 0x002e290c, standalone MC dialog @ 0x002e2950,
    //    and boot MC check states 0..5 / 16..33 while boot_done @ 0x00256180 == 0)
    mem.write32(0x00256180u, 1u); // Boot done
    mem.write32(0x002e290cu, 0u);
    mem.write32(0x002e2950u, 0u);
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), false);
    mem.write32(0x002e290cu, 0x00001234u); // Invalid low address
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), false);
    mem.write32(0x002e290cu, 0x00450000u); // Valid CSaveMenuControler
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), true);
    mem.write32(0x002e290cu, 0u);
    mem.write32(0x002e2950u, 0x00460000u); // Standalone system-save dialog
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), true);
    mem.write32(0x002e2950u, 0u);
    // Boot MC check states (boot_done == 0): states 0..5 & 16..33 are active, logos 6..15 are excluded
    mem.write32(0x00256180u, 0u);
    mem.write16(kLogoStateAddr, 2u);  // Boot MC check
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), true);
    mem.write16(kLogoStateAddr, 7u);  // Company logo 1 -> excluded
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), false);
    mem.write16(kLogoStateAddr, 27u); // Boot system data load
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), true);
    mem.write32(0x00256180u, 1u);     // Boot finished -> inactive
    EXPECT_EQ(bfe::hle_is_save_screen_active(&mem), false);

    // 3. Event battle true widescreen active immediately on dive-in (main_st == 11/13/14/15)
    constexpr uint32_t kMenuObjAddr = 0x00400000u;
    constexpr uint32_t kMgrAddr     = 0x00410000u;
    constexpr uint32_t kVpAddr      = 0x00410400u;
    mem.write32(0x00299c44u, 0u); // in_battle = 0
    mem.write32(0x002e2908u, kMenuObjAddr);
    mem.write16(kMenuObjAddr + 34u, 0u); // menu_st = closed
    mem.write32(0x002e2910u, 0u);
    mem.write32(0x002e2940u, 0u);
    mem.write32(0x00343420u, kMgrAddr);
    mem.write32(kMgrAddr + 56u, kVpAddr);
    mem.write32(kVpAddr + 16u, 640u);
    mem.write32(kVpAddr + 20u, 480u); // Full-height battle viewport

    bfe::AppUiController ui;
    ui.init("", "assets/wallpaper.png");
    // Even when ADV display mode is 4:3 FIT, dive-in event battle must go 16:9 immediately
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);

    bfe::HleConfig hcfg{};
    hcfg.ui = &ui;
    bfe::hle_init(hcfg);

    for (uint32_t mst : { 11u, 13u, 14u, 15u }) {
        bfe::reset_scene_detector_state();
        mem.write32(0x002e2ba8u, mst); // main_st = dive-in / event battle entry
        mem.write32(0x002e2bacu, 1u);
        bfe::SceneMode mode = bfe::SceneMode::Other;
        bool backlog = false;
        bfe::detect_game_scene(&mem, mode, backlog);
        EXPECT_EQ(mode == bfe::SceneMode::AdvNormal, true);
        EXPECT_EQ(backlog, false);
    }

    // Trigger event-battle map draw while in main_st == 15 (mid-air dive descent before landing)
    bfe::reset_scene_detector_state();
    mem.write32(0x002e2ba8u, 15u);
    mem.write32(0x002e2bacu, 1u);
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(bfe::hle_is_event_battle_active(), true);
    EXPECT_EQ(mem.read32(kVpAddr + 16u), bfe::kBattleWideVirtWU32);
    EXPECT_EQ(ui.display_config().event_battle_active, true);
    EXPECT_EQ(ui.display_config().battle_virt_w, bfe::kBattleWideVirtW);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, ui.display_config()), false);

    // Trigger event-battle map draw while in SceneMode::Other (e.g. main_st==0, sub_st==39 scripted wait
    // or post-battle g_in_adv_story==false with sub_st==1): must STILL activate true widescreen immediately!
    bfe::reset_scene_detector_state();
    mem.write32(0x002e2ba8u, 0u);
    mem.write32(0x002e2bacu, 39u); // Scripted animation/dive wait (detect_game_scene -> Other)
    mem.write32(kVpAddr + 16u, 640u);
    {
        bfe::SceneMode mode = bfe::SceneMode::AdvNormal;
        bool backlog = false;
        bfe::detect_game_scene(&mem, mode, backlog);
        EXPECT_EQ(mode == bfe::SceneMode::Other, true);
    }
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(bfe::hle_is_event_battle_active(), true);
    EXPECT_EQ(mem.read32(kVpAddr + 16u), bfe::kBattleWideVirtWU32);
    EXPECT_EQ(ui.display_config().event_battle_active, true);
    EXPECT_EQ(ui.display_config().battle_virt_w, bfe::kBattleWideVirtW);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, ui.display_config()), false);
    {
        bfe::GsVertex tile[3]{};
        tile[0].x = 0.0f;   tile[0].y = 0.0f;   tile[0].z = -2.0f;
        tile[1].x = 848.0f; tile[1].y = 0.0f;   tile[1].z = -2.0f;
        tile[2].x = 848.0f; tile[2].y = 448.0f; tile[2].z = -2.0f;
        bool ui_started = false;
        EXPECT_EQ(bfe::is_adv_wide_bg_layer(tile, 3, true, ui.display_config(), ui_started), true);
        auto tr = bfe::compute_screen_transform(960, 544, ui.display_config(), true);
        EXPECT_EQ(tr.ox, 0.0f);
        EXPECT_EQ(std::abs(tr.sx - (960.0f / bfe::kBattleWideVirtW)) < 0.001f, true);
    }
}

void test_event_battle_cg_overlay_16_9() {
    bfe::EeMemory mem;
    bfe::reset_scene_detector_state();

    constexpr uint32_t kMenuObj = 0x00400000u;
    constexpr uint32_t kMgrAddr = 0x00410000u;
    constexpr uint32_t kVpAddr  = 0x00411000u;
    constexpr uint32_t kBgObj   = 0x00420000u;
    constexpr uint32_t kBgTex   = 0x00430000u;
    mem.write32(0x00299c44u, 0u); // in_battle = 0 (ADV event battle)
    mem.write32(0x002e2908u, kMenuObj);
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(0x002e2ba8u, 0u); // main_st = 0
    mem.write32(0x002e2bacu, 2u); // sub_st = 2 (ADV dialogue)
    mem.write32(0x00343420u, kMgrAddr);
    mem.write32(kMgrAddr + 56u, kVpAddr);
    mem.write32(kVpAddr + 16u, 640u);
    mem.write32(kVpAddr + 20u, 480u);

    bfe::AppUiController ui;
    ui.init("", "");
    ui.toggle_adv_display_mode(); // FIT_4_3 -> WIDE_16_9 (updates both cfg_ and disp_)
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::WIDE_16_9, true);
    bfe::HleConfig cfg{};
    cfg.ui = &ui;
    bfe::hle_init(cfg);

    // 1. hle_has_active_adv_bg() checks both kBgObjPtr and loaded texture *(bg_obj + 4)
    EXPECT_EQ(bfe::hle_has_active_adv_bg(&mem), false);
    mem.write32(bfe::adv_addr::kBgObjPtr, kBgObj);
    mem.write32(kBgObj + 4u, 0u); // bg_id < 0 placeholder without texture
    EXPECT_EQ(bfe::hle_has_active_adv_bg(&mem), false);
    mem.write32(kBgObj + 4u, kBgTex);
    EXPECT_EQ(bfe::hle_has_active_adv_bg(&mem), true);
    mem.write32(bfe::adv_addr::kBgObjPtr, 0u);

    // 2. Normal event battle (no CG): 848px true widescreen is active
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(bfe::hle_is_event_battle_active(), true);
    EXPECT_EQ(ui.display_config().event_battle_active, true);
    EXPECT_EQ(ui.display_config().battle_virt_w, bfe::kBattleWideVirtW);
    EXPECT_EQ(mem.read32(0x003AAD74u), 0x44540000u); // 848.0f

    // 3. Full-screen 1-sheet CG appears during event battle while 2D map keeps drawing underneath
    mem.write32(bfe::adv_addr::kBgObjPtr, kBgObj);
    mem.write32(kBgObj + 4u, kBgTex);
    bfe::hle_notify_event_battle_map_drawn(&mem);

    // Event battle rewind-disable flag stays true, but display switches to ADV 16:9 full-screen
    EXPECT_EQ(bfe::hle_is_event_battle_active(), true);
    EXPECT_EQ(ui.display_config().event_battle_active, false);
    EXPECT_EQ(ui.display_config().battle_virt_w, 640.0f);
    EXPECT_EQ(mem.read32(0x003AAD74u), 0x44200000u); // H3D cull restored to 640.0f
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, ui.display_config()), false);
    {
        bfe::GsVertex cg[3]{};
        cg[0].x = 0.0f;   cg[0].y = 0.0f;   cg[0].z = 0.0f;
        cg[1].x = 640.0f; cg[1].y = 0.0f;   cg[1].z = 0.0f;
        cg[2].x = 640.0f; cg[2].y = 448.0f; cg[2].z = 0.0f;
        bool ui_started = false;
        EXPECT_EQ(bfe::is_adv_wide_bg_layer(cg, 3, true, ui.display_config(), ui_started), true);
        auto tr = bfe::compute_screen_transform(960, 544, ui.display_config(), true);
        // Full 16:9 zoom (640 -> 960, sx=1.5, ox=0), NOT left-aligned 4:3 (sx=960/848=1.132)
        EXPECT_EQ(std::abs(tr.sx - 1.5f) < 0.001f, true);
        EXPECT_EQ(std::abs(tr.ox - 0.0f) < 0.001f, true);
    }

    // 4. Same event-battle CG with 4:3 option: centered 4:3 + wallpaper (no left-aligned 4:3 + 2D map)
    ui.toggle_adv_display_mode(); // WIDE_16_9 -> FIT_4_3
    EXPECT_EQ(ui.config().adv_display_mode == bfe::AdvDisplayMode::FIT_4_3, true);
    EXPECT_EQ(bfe::should_draw_wallpaper(960, 544, ui.display_config()), true);
    {
        auto tr = bfe::compute_screen_transform(960, 544, ui.display_config(), false);
        const float expected_ox = (960.0f - 544.0f * (4.0f / 3.0f)) * 0.5f;
        EXPECT_EQ(std::abs(tr.ox - expected_ox) < 0.1f, true);
    }
    ui.toggle_adv_display_mode(); // FIT_4_3 -> WIDE_16_9

    // 5. CG cleared -> immediately restores 848px true widescreen event battle on the next map draw
    mem.write32(bfe::adv_addr::kBgObjPtr, 0u);
    bfe::hle_notify_event_battle_map_drawn(&mem);
    EXPECT_EQ(ui.display_config().event_battle_active, true);
    EXPECT_EQ(ui.display_config().battle_virt_w, bfe::kBattleWideVirtW);
    EXPECT_EQ(mem.read32(0x003AAD74u), 0x44540000u); // 848.0f

    // 6. Transient sub_st (e.g. sub_st=1/3 fade/script) during event battle stays AdvNormal even if g_in_adv_story==false
    mem.write32(0x002e2bacu, 1u);
    {
        bfe::SceneMode mode = bfe::SceneMode::Other;
        bool backlog = false;
        bfe::detect_game_scene(&mem, mode, backlog);
        EXPECT_EQ(mode == bfe::SceneMode::AdvNormal, true);
    }
    bfe::reset_scene_detector_state();
}

void test_adv_turbo_jump() {
    bfe::AppUiController ui;
    ui.init("", "");
    ui.set_scene_state(bfe::SceneMode::Other, false);

    // 1. R1 + RIGHT outside ADV normal does not trigger turbo jump
    uint16_t out = ui.process_pad_input(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT);
    EXPECT_EQ(ui.is_adv_jump_active(), false);
    EXPECT_EQ(out, static_cast<uint16_t>(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT));
    ui.process_pad_input(0);

    // 2. R1 + RIGHT in normal ADV starts turbo jump and drives R1 (+ initial 3-frame CIRCLE pulse)
    ui.set_scene_state(bfe::SceneMode::AdvNormal, false);
    out = ui.process_pad_input(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT);
    EXPECT_EQ(ui.is_adv_jump_active(), true);
    EXPECT_EQ(out, static_cast<uint16_t>(bfe::PS2_BTN_R1 | bfe::PS2_BTN_CIRCLE));
    out = ui.process_pad_input(0);
    EXPECT_EQ(out, static_cast<uint16_t>(bfe::PS2_BTN_R1 | bfe::PS2_BTN_CIRCLE));
    out = ui.process_pad_input(0);
    EXPECT_EQ(out, static_cast<uint16_t>(bfe::PS2_BTN_R1 | bfe::PS2_BTN_CIRCLE));
    out = ui.process_pad_input(0);
    EXPECT_EQ(out, bfe::PS2_BTN_R1);

    // 3. CIRCLE cancels turbo jump and is suppressed until released
    out = ui.process_pad_input(bfe::PS2_BTN_CIRCLE);
    EXPECT_EQ(ui.is_adv_jump_active(), false);
    EXPECT_EQ((out & bfe::PS2_BTN_CIRCLE) == 0u, true);
    EXPECT_EQ(ui.display_config().overlay.toast_text == "JUMP CANCELLED", true);
    out = ui.process_pad_input(bfe::PS2_BTN_CIRCLE);
    EXPECT_EQ((out & bfe::PS2_BTN_CIRCLE) == 0u, true);
    ui.process_pad_input(0);

    // 4. CROSS cancels turbo jump and is suppressed until released (no accidental rewind)
    ui.process_pad_input(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT);
    EXPECT_EQ(ui.is_adv_jump_active(), true);
    ui.process_pad_input(0);
    out = ui.process_pad_input(bfe::PS2_BTN_CROSS);
    EXPECT_EQ(ui.is_adv_jump_active(), false);
    EXPECT_EQ((out & bfe::PS2_BTN_CROSS) == 0u, true);
    ui.process_pad_input(0);

    // 5. Second R1 + RIGHT toggles jump off and suppresses raw R1 until released
    ui.process_pad_input(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT);
    EXPECT_EQ(ui.is_adv_jump_active(), true);
    ui.process_pad_input(0);
    out = ui.process_pad_input(bfe::PS2_BTN_R1 | bfe::PS2_BTN_RIGHT);
    EXPECT_EQ(ui.is_adv_jump_active(), false);
    EXPECT_EQ(out, 0u);
    out = ui.process_pad_input(bfe::PS2_BTN_R1);
    EXPECT_EQ((out & bfe::PS2_BTN_R1) == 0u, true);
    ui.process_pad_input(0);

    // 6. Stop-reason detection across ADV states, event battle, choice, setup menu, and OPEN COMBAT battle
    bfe::EeMemory mem;
    constexpr uint32_t kMenuObj = 0x00410000u;
    constexpr uint32_t kSaveObj = 0x00420000u;
    mem.write32(0x002e2908u, kMenuObj);
    mem.write16(kMenuObj + 34u, 0u);
    mem.write32(bfe::adv_addr::kSaveObjPtr, kSaveObj);
    mem.write32(0x00299c44u, 0u);
    mem.write32(bfe::adv_addr::kMainState, 0u);
    mem.write32(bfe::adv_addr::kSubState, 2u); // Normal text wait
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::None, true);

    // Event-battle dive (main_st=11, sub_st=39, in_battle=0) MUST continue jumping
    mem.write32(bfe::adv_addr::kMainState, 11u);
    mem.write32(bfe::adv_addr::kSubState, 39u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::None, true);

    // Choice prompt (sub_st=9 or sel_ptr!=0) -> Choice
    mem.write32(bfe::adv_addr::kMainState, 0u);
    mem.write32(bfe::adv_addr::kSubState, 9u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::Choice, true);
    mem.write32(bfe::adv_addr::kSubState, 2u);
    mem.write32(bfe::adv_addr::kSelObjPtr, 0x00430000u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::Choice, true);
    mem.write32(bfe::adv_addr::kSelObjPtr, 0u);

    // Setup / briefing / weapon menus -> SetupMenu
    mem.write32(bfe::adv_addr::kModalObjPtr, 0x00440000u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SetupMenu, true);
    mem.write32(bfe::adv_addr::kModalObjPtr, 0u);
    mem.write32(bfe::adv_addr::kSubState, 27u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SetupMenu, true);
    mem.write32(bfe::adv_addr::kSubState, 20u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SetupMenu, true);
    mem.write32(bfe::adv_addr::kSubState, 41u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SetupMenu, true);

    // Standalone save / Movie / Title / Full Battle (OPEN COMBAT)
    mem.write32(bfe::adv_addr::kSubState, 38u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SaveScreen, true);
    mem.write32(bfe::adv_addr::kSubState, 17u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::Movie, true);
    mem.write32(bfe::adv_addr::kSubState, 19u);
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::SceneExit, true);
    mem.write32(bfe::adv_addr::kSubState, 2u);
    mem.write32(0x00299c44u, 1u); // Full battle (OPEN COMBAT)
    EXPECT_EQ(bfe::hle_check_adv_jump_stop_reason(&mem) == bfe::AdvJumpStopReason::Battle, true);
    mem.write32(0x00299c44u, 0u);

    // 7. Unread text ALWAYS stops turbo jump even when game's Skip-All option (kSysSkipAllConfig==0) is enabled;
    //    read lines (native or cross-route) keep jumping and fast-forward VSync / skip GPU draws.
    bfe::GsState gs;
    bfe::HleConfig hcfg{};
    hcfg.ui = &ui;
    hcfg.gs = &gs;
    bfe::hle_init(hcfg);
    bfe::reset_scene_detector_state();
    bfe::hle_adv_read_text_manager().reset();

    bfe::CpuContext ctx;
    ctx.mem = &mem;
    mem.write16(bfe::adv_read_addr::kSysSkipAllConfig, 0u); // Game set to Skip All!
    mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffScenarioId, 10u);
    mem.write16(bfe::adv_read_addr::kSysReadMaxArray + 10u * 2u, 5u); // cmd_idx < 5 is native read

    constexpr uint32_t kTextAddr = 0x00450000u;
    const char* read_line = "This is a previously read dialogue line.";
    for (size_t i = 0; read_line[i]; ++i) mem.write8(kTextAddr + static_cast<uint32_t>(i), static_cast<uint8_t>(read_line[i]));
    mem.write8(kTextAddr + static_cast<uint32_t>(std::strlen(read_line)), 0u);

    ui.start_adv_jump();
    EXPECT_EQ(ui.is_adv_jump_active(), true);

    // Native read line (cmd_idx=2 < 5): jump continues
    mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 2u);
    ctx.set_u32(4, 101u);
    ctx.set_u32(5, kTextAddr);
    bfe::hle_adv_push_backlog(ctx);
    EXPECT_EQ(ui.is_adv_jump_active(), true);

    // VSync fast-forward: frames 1..15 skip real VSync & enable gs.skip_draw(), frame 16 renders normally
    const uint64_t vsync_before = bfe::hle_get_stats().vsync_count;
    for (int f = 1; f <= 15; ++f) {
        mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, static_cast<uint32_t>(2 + f));
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true);
        EXPECT_EQ(gs.skip_draw(), true);
    }
    EXPECT_EQ(bfe::hle_get_stats().vsync_count, vsync_before); // 15 fast frames skipped real VSync
    mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 20u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f7e78u), true); // 16th frame presents UI/toast
    EXPECT_EQ(gs.skip_draw(), false);
    EXPECT_EQ(bfe::hle_get_stats().vsync_count, vsync_before + 1u);

    // Now simulate an UNREAD line (cmd_idx=25 >= 5, not in cross-route DB) while Skip-All==0
    gs.set_skip_draw(true);
    mem.write8(0x002e2bc1u, 1u);
    mem.write8(bfe::adv_addr::kSkipHoldFlag, 1u);
    mem.write8(bfe::adv_addr::kSkipToggleFlag, 1u);
    const char* unread_line = "Brand new unseen dialogue text that must stop the jump!";
    for (size_t i = 0; unread_line[i]; ++i) mem.write8(kTextAddr + static_cast<uint32_t>(i), static_cast<uint8_t>(unread_line[i]));
    mem.write8(kTextAddr + static_cast<uint32_t>(std::strlen(unread_line)), 0u);
    mem.write32(kSaveObj + bfe::adv_read_addr::kSaveOffCmdIdx, 25u);
    ctx.set_u32(4, 102u);
    ctx.set_u32(5, kTextAddr);
    bfe::hle_adv_push_backlog(ctx);

    EXPECT_EQ(ui.is_adv_jump_active(), false);
    EXPECT_EQ(gs.skip_draw(), false);
    EXPECT_EQ(mem.read8(0x002e2bc1u), 0u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipHoldFlag), 0u);
    EXPECT_EQ(mem.read8(bfe::adv_addr::kSkipToggleFlag), 0u);
    EXPECT_EQ(ui.display_config().overlay.toast_text == "UNREAD TEXT - JUMP STOPPED", true);

    bfe::reset_scene_detector_state();
}

void test_event_battle_camera_clamp_widescreen() {
    bfe::EeMemory mem;
    constexpr uint32_t kVpAddr     = 0x00400000u;
    constexpr uint32_t kBoundsAddr = 0x00401000u;

    // Set map bounds pointer *(0x00341a84) -> kBoundsAddr
    // Real RYAN11.BIN chapter 10 room bounds: right edge = 2928 (max_x = 2608 at 4:3, 2504 at 848px wide)
    mem.write32(0x00341a84u, kBoundsAddr);
    mem.write32(kBoundsAddr + 0u,  0u);     // left
    mem.write32(kBoundsAddr + 4u,  0u);     // top
    mem.write32(kBoundsAddr + 8u,  2928u);  // right
    mem.write32(kBoundsAddr + 12u, 2000u);  // bottom

    // Normal 1x zoom (zoom_x = zoom_y = 256), widescreen half_w = 424, half_h = 240
    mem.write32(kVpAddr + 244u, 256u);
    mem.write32(kVpAddr + 248u, 256u);
    mem.write16(kVpAddr + 40u,  424u);
    mem.write16(kVpAddr + 42u,  240u);

    // 1. Right-edge target within 4:3 bounds (2560 <= 2608) but beyond 848px widescreen clamp (2504)
    int32_t tx = 2560, ty = 1250;
    bfe::clamp_battle_camera_target(&mem, kVpAddr, tx, ty);
    EXPECT_EQ(tx, 2504);
    EXPECT_EQ(ty, 1250);

    // 2. Left-edge target within 4:3 bounds (360 >= 320) but beyond 848px widescreen clamp (424)
    tx = 360; ty = 100;
    bfe::clamp_battle_camera_target(&mem, kVpAddr, tx, ty);
    EXPECT_EQ(tx, 424);
    EXPECT_EQ(ty, 240);

    // 3. Interior target remains unchanged
    tx = 1500; ty = 1000;
    bfe::clamp_battle_camera_target(&mem, kVpAddr, tx, ty);
    EXPECT_EQ(tx, 1500);
    EXPECT_EQ(ty, 1000);

    // 4. Zoomed viewport (zoom_x != 256): half_w = vp+24 - ((vp+32 - vp+48) >> 1)
    mem.write32(kVpAddr + 244u, 512u);
    mem.write32(kVpAddr + 32u,  848u);
    mem.write32(kVpAddr + 48u,  424u);
    mem.write32(kVpAddr + 36u,  480u);
    mem.write32(kVpAddr + 52u,  240u);
    mem.write16(kVpAddr + 24u,  424u); // half_w = 424 - 212 = 212
    mem.write16(kVpAddr + 26u,  240u); // half_h = 240 - 120 = 120
    tx = 2800; ty = 1950;
    bfe::clamp_battle_camera_target(&mem, kVpAddr, tx, ty);
    EXPECT_EQ(tx, 2928 - 212);
    EXPECT_EQ(ty, 2000 - 120);

    // 5. Narrow map (width < 848 -> min_x > max_x): func_001c1830 applies min then max, yielding max_x
    mem.write32(kVpAddr + 244u, 256u);
    mem.write32(kVpAddr + 248u, 256u);
    mem.write32(kBoundsAddr + 8u, 640u); // min_x = 424, max_x = 216
    tx = 320; ty = 500;
    bfe::clamp_battle_camera_target(&mem, kVpAddr, tx, ty);
    EXPECT_EQ(tx, 216);
    EXPECT_EQ(ty, 500);
}

void test_audio_adxt_stop_and_destroy_frees_memory() {
    // Build a valid minimal CRI ADX v3 2ch 44.1kHz stream (64 blocks = 2048 samples)
    constexpr uint32_t kDataOff = 44u;
    constexpr uint32_t kBlocks  = 64u;
    constexpr uint32_t kTotalSamples = kBlocks * 32u;
    std::vector<uint8_t> adx(kDataOff + kBlocks * 18u * 2u, 0u);
    adx[0] = 0x80u; adx[1] = 0x00u;
    adx[2] = 0x00u; adx[3] = static_cast<uint8_t>(kDataOff - 4u);
    adx[4] = 3u;    // ADX standard
    adx[5] = 18u;   // block_size
    adx[6] = 4u;    // bitdepth
    adx[7] = 2u;    // channels
    // sample_rate = 44100 (0x0000AC44)
    adx[8] = 0x00u; adx[9] = 0x00u; adx[10] = 0xACu; adx[11] = 0x44u;
    // total_samples
    adx[12] = static_cast<uint8_t>((kTotalSamples >> 24) & 0xFFu);
    adx[13] = static_cast<uint8_t>((kTotalSamples >> 16) & 0xFFu);
    adx[14] = static_cast<uint8_t>((kTotalSamples >> 8)  & 0xFFu);
    adx[15] = static_cast<uint8_t>(kTotalSamples & 0xFFu);
    adx[16] = 0x01u; adx[17] = 0xF4u; // hp_freq = 500 Hz
    adx[18] = 3u;    // version 3

    bfe::AudioMixer mixer;
    mixer.init(false);

    // 1. Start on handle 0x7F200000 -> allocated bytes > 0, stat == 3 (PLAYING)
    EXPECT_EQ(mixer.adxt_start_mem(0x7F200000u, adx.data(), adx.size()), true);
    EXPECT_EQ(mixer.adxt_stream_count(), size_t(1));
    EXPECT_EQ(mixer.adxt_allocated_bytes() >= adx.size(), true);
    EXPECT_EQ(mixer.adxt_get_stat(0x7F200000u), 3);

    // 2. Stop releases track buffers while preserving PLAYEND stat (5)
    mixer.adxt_stop(0x7F200000u);
    EXPECT_EQ(mixer.adxt_get_stat(0x7F200000u), 5);
    EXPECT_EQ(mixer.adxt_allocated_bytes(), size_t(0));

    // 3. Destroy removes stream entry completely (stat == 0)
    mixer.adxt_destroy(0x7F200000u);
    EXPECT_EQ(mixer.adxt_stream_count(), size_t(0));
    EXPECT_EQ(mixer.adxt_get_stat(0x7F200000u), 0);

    // 4. Repeated create/play/destroy cycles across fresh handles must not leak
    for (uint32_t i = 0; i < 10u; ++i) {
        uint32_t h = 0x7F200010u + i * 0x10u;
        EXPECT_EQ(mixer.adxt_start_mem(h, adx.data(), adx.size()), true);
        EXPECT_EQ(mixer.adxt_stream_count(), size_t(1));
        mixer.adxt_destroy(h);
        EXPECT_EQ(mixer.adxt_stream_count(), size_t(0));
        EXPECT_EQ(mixer.adxt_allocated_bytes(), size_t(0));
    }

    mixer.shutdown();
}

void test_quad_spatial_matcher_chapter_title() {
    using bfe::QuadSpatialMatcher;
    QuadSpatialMatcher matcher;

    // 1. Simulate ADV chapter title CChapterHex grid: 72 columns x 13 rows = 936 identical-UV quads
    constexpr uint64_t kHexTex = 0x1122334455667788ull;
    constexpr uint8_t  kFlags  = 1u | 2u | 4u; // textured + modulate + blend
    constexpr int kCols = 72;
    constexpr int kRows = 13;
    constexpr int kTotalHex = kCols * kRows; // 936 quads (1872 triangles)

    matcher.clear();
    matcher.reserve(kTotalHex);
    for (int col = 0; col < kCols; ++col) {
        float x = static_cast<float>(col * 9) * 1.5f;
        float y_off = (col & 1) ? 13.0f : 0.0f;
        for (int row = 0; row < kRows; ++row) {
            float y = (static_cast<float>(row * 26) + y_off) * 1.214f;
            uint32_t vtx_start = static_cast<uint32_t>((col * kRows + row) * 6);
            matcher.add_prev(kHexTex, vtx_start, x, y, 13.5f, 31.5f,
                             0.0f, 0.0f, 0.25f, 0.25f, kFlags);
        }
    }

    size_t total_probes = 0;
    for (int col = 0; col < kCols; ++col) {
        float x = static_cast<float>(col * 9) * 1.5f;
        float y_off = (col & 1) ? 13.0f : 0.0f;
        for (int row = 0; row < kRows; ++row) {
            float y = (static_cast<float>(row * 26) + y_off) * 1.214f;
            uint32_t expected_vtx = static_cast<uint32_t>((col * kRows + row) * 6);
            float d2 = -1.0f;
            size_t probes = 0;
            int idx = matcher.match_and_consume(kHexTex, kFlags, true,
                                                x, y, 13.5f, 31.5f,
                                                0.0f, 0.0f, 0.25f, 0.25f,
                                                d2, &probes);
            EXPECT_EQ(idx >= 0, true);
            EXPECT_EQ(matcher.quads()[idx].vtx_start, expected_vtx);
            EXPECT_EQ(d2 < 1e-4f, true);
            total_probes += probes;
        }
    }
    std::printf("    (936 identical-UV chapter hex quads: total_probes=%lu, avg=%.2f/quad)\n",
                static_cast<unsigned long>(total_probes),
                static_cast<double>(total_probes) / static_cast<double>(kTotalHex));
    // Old single-bucket O(N^2) scan did ~876,000 probes for 936 identical-UV quads.
    // 64x64px spatial hashing + early exit + O(1) unlink must stay well under 12,000 probes.
    EXPECT_EQ(total_probes < 12000u, true);

    // 2. Moving textured sprites crossing 64px cell boundaries + range cutoff (64px)
    matcher.clear();
    matcher.add_prev(0xAAA1ull, 100u, 63.0f, 63.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f, kFlags);
    matcher.add_prev(0xAAA2ull, 200u, 10.0f, 10.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f, kFlags);
    matcher.add_prev(0xAAA3ull, 300u, 10.0f, 100.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f, kFlags);

    float d2 = 0.0f;
    int m1 = matcher.match_and_consume(0xAAA1ull, kFlags, true, 65.0f, 65.0f, 32.0f, 32.0f,
                                       0.0f, 0.0f, 1.0f, 1.0f, d2);
    EXPECT_EQ(m1 >= 0, true);
    EXPECT_EQ(matcher.quads()[m1].vtx_start, 100u);
    EXPECT_EQ(std::fabs(d2 - 8.0f) < 1e-3f, true);

    int m2 = matcher.match_and_consume(0xAAA2ull, kFlags, true, 70.0f, 10.0f, 32.0f, 32.0f,
                                       0.0f, 0.0f, 1.0f, 1.0f, d2);
    EXPECT_EQ(m2 >= 0, true);
    EXPECT_EQ(matcher.quads()[m2].vtx_start, 200u);

    int m3 = matcher.match_and_consume(0xAAA3ull, kFlags, true, 75.0f, 100.0f, 32.0f, 32.0f,
                                       0.0f, 0.0f, 1.0f, 1.0f, d2);
    EXPECT_EQ(m3, -1); // 65px > 64px max distance

    // 3. Untextured fade quads: match within 1px across cell edge, reject > 1px move
    constexpr uint8_t kUntexFlags = 4u; // textured=0, blend=1
    matcher.clear();
    matcher.add_prev(0ull, 400u, 63.8f, 63.8f, 640.0f, 448.0f, 0.0f, 0.0f, 0.0f, 0.0f, kUntexFlags);
    matcher.add_prev(0ull, 500u, 200.0f, 200.0f, 100.0f, 40.0f, 0.0f, 0.0f, 0.0f, 0.0f, kUntexFlags);

    int u1 = matcher.match_and_consume(0ull, kUntexFlags, false, 64.2f, 64.2f, 640.0f, 448.0f,
                                       0.0f, 0.0f, 0.0f, 0.0f, d2);
    EXPECT_EQ(u1 >= 0, true);
    EXPECT_EQ(matcher.quads()[u1].vtx_start, 400u);

    int u2 = matcher.match_and_consume(0ull, kUntexFlags, false, 202.0f, 200.0f, 100.0f, 40.0f,
                                       0.0f, 0.0f, 0.0f, 0.0f, d2);
    EXPECT_EQ(u2, -1);

    // 4. 100 stacked identical quads at the same point: O(1) unlink consumes each in 1 probe
    matcher.clear();
    for (int i = 0; i < 100; ++i) {
        matcher.add_prev(kHexTex, static_cast<uint32_t>(i * 6), 320.0f, 240.0f, 16.0f, 16.0f,
                         0.0f, 0.0f, 0.5f, 0.5f, kFlags);
    }
    size_t stacked_probes = 0;
    for (int i = 0; i < 100; ++i) {
        size_t p = 0;
        int idx = matcher.match_and_consume(kHexTex, kFlags, true, 320.0f, 240.0f, 16.0f, 16.0f,
                                            0.0f, 0.0f, 0.5f, 0.5f, d2, &p);
        EXPECT_EQ(idx >= 0, true);
        stacked_probes += p;
    }
    EXPECT_EQ(stacked_probes, 100u);
}

void test_rtc_clock_and_mc_timestamps() {
    namespace fs = std::filesystem;
    std::string test_dir = "logs/rtc_mc_unit_test";
    std::error_code ec;
    fs::remove_all(test_dir, ec);

    bfe::clear_hle_hooks();
    bfe::HleConfig cfg{};
    cfg.save_root = test_dir;
    bfe::hle_init(cfg);

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;
    ctx.set_u32(29, 0x01F00000u);

    // 1. sceCdReadClock (0x001fc450) must return current local time in valid BCD (not fixed 2005/04/07 12:15:30)
    std::time_t before = std::time(nullptr);
    constexpr uint32_t kClkAddr = 0x00101000u;
    ctx.set_u32(4, kClkAddr);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fc450u), true);
    EXPECT_EQ(ctx.s32(2), 1);
    std::time_t after = std::time(nullptr);

    auto from_bcd = [](uint8_t b) -> int {
        if ((b & 0x0Fu) > 9u || ((b >> 4) & 0x0Fu) > 9u) return -1;
        return static_cast<int>(((b >> 4) & 0x0Fu) * 10u + (b & 0x0Fu));
    };

    EXPECT_EQ(mem.read8(kClkAddr + 0), 0x00u); // stat = OK
    int clk_sec   = from_bcd(mem.read8(kClkAddr + 1));
    int clk_min   = from_bcd(mem.read8(kClkAddr + 2));
    int clk_hour  = from_bcd(mem.read8(kClkAddr + 3));
    int clk_day   = from_bcd(mem.read8(kClkAddr + 5));
    int clk_month = from_bcd(mem.read8(kClkAddr + 6));
    int clk_year2 = from_bcd(mem.read8(kClkAddr + 7));
    EXPECT_EQ(clk_sec >= 0 && clk_sec <= 59, true);
    EXPECT_EQ(clk_min >= 0 && clk_min <= 59, true);
    EXPECT_EQ(clk_hour >= 0 && clk_hour <= 23, true);
    EXPECT_EQ(clk_day >= 1 && clk_day <= 31, true);
    EXPECT_EQ(clk_month >= 1 && clk_month <= 12, true);
    EXPECT_EQ(clk_year2 >= 0 && clk_year2 <= 99, true);

    std::tm lt_before{}, lt_after{};
    localtime_r(&before, &lt_before);
    localtime_r(&after, &lt_after);
    // Reconstruct time_t from BCD fields using host century
    std::tm lt_clk = lt_before;
    lt_clk.tm_year  = ((lt_before.tm_year + 1900) / 100) * 100 + clk_year2 - 1900;
    lt_clk.tm_mon   = clk_month - 1;
    lt_clk.tm_mday  = clk_day;
    lt_clk.tm_hour  = clk_hour;
    lt_clk.tm_min   = clk_min;
    lt_clk.tm_sec   = clk_sec;
    lt_clk.tm_isdst = -1;
    std::time_t clk_tt = std::mktime(&lt_clk);
    EXPECT_EQ(clk_tt >= before - 2 && clk_tt <= after + 2, true);

    // 2. GetOsdConfigParam (syscall 0x4B) must zero-initialize *param so garbage on stack cannot shift timezone
    constexpr uint32_t kOsdAddr = 0x00101040u;
    mem.write32(kOsdAddr, 0xDEADBEEFu);
    ctx.set_u32(3, 0x4Bu);
    ctx.set_u32(4, kOsdAddr);
    bfe::handle_syscall(ctx, 0x002435d4u);
    EXPECT_EQ(ctx.s32(2), 0);
    EXPECT_EQ(mem.read32(kOsdAddr), 0u);

    // 3. sceMcGetDir (0x001febc8) must populate _Create/_Modify from actual file timestamps
    auto sync_res = [&]() -> int32_t {
        ctx.set_u32(4, 0);
        ctx.set_u32(5, 0x00100100u);
        ctx.set_u32(6, 0x00100104u);
        if (!bfe::try_invoke_hle(ctx, 0x001fe8b8u) || ctx.s32(2) != 1) return -999;
        return static_cast<int32_t>(mem.read32(0x00100104u));
    };

    const char* dir_name = "/BISLPM-65904";
    for (size_t i = 0; i <= std::strlen(dir_name); ++i) mem.write8(0x00100300u + i, dir_name[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100300u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe3b8u), true);
    EXPECT_EQ(sync_res(), 0);

    std::time_t file_before = std::time(nullptr);
    const char* file_name = "/BISLPM-65904/save01";
    for (size_t i = 0; i <= std::strlen(file_name); ++i) mem.write8(0x00100340u + i, file_name[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100340u); ctx.set_u32(7, 0x202u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe290u), true);
    int32_t fd = sync_res();
    EXPECT_EQ(fd > 0, true);
    mem.write32(0x00100400u, 0x12345678u);
    ctx.set_u32(4, static_cast<uint32_t>(fd)); ctx.set_u32(5, 0x00100400u); ctx.set_u32(6, 4u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe740u), true);
    EXPECT_EQ(sync_res(), 4);
    ctx.set_u32(4, static_cast<uint32_t>(fd));
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001fe3f0u), true);
    EXPECT_EQ(sync_res(), 0);
    std::time_t file_after = std::time(nullptr);

    const char* pat = "/BISLPM-65904/save01";
    for (size_t i = 0; i <= std::strlen(pat); ++i) mem.write8(0x00100380u + i, pat[i]);
    ctx.set_u32(4, 0); ctx.set_u32(5, 0); ctx.set_u32(6, 0x00100380u); ctx.set_u32(7, 0);
    ctx.set_u32(8, 4); ctx.set_u32(9, 0x00100500u);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001febc8u), true);
    EXPECT_EQ(sync_res(), 1);
    EXPECT_EQ(mem.read_cstr(0x00100500u + 0x20u, 32) == "save01", true);

    std::tm lt_mc{};
    lt_mc.tm_sec   = mem.read8(0x00100500u + 0x08u + 1);
    lt_mc.tm_min   = mem.read8(0x00100500u + 0x08u + 2);
    lt_mc.tm_hour  = mem.read8(0x00100500u + 0x08u + 3);
    lt_mc.tm_mday  = mem.read8(0x00100500u + 0x08u + 4);
    lt_mc.tm_mon   = static_cast<int>(mem.read8(0x00100500u + 0x08u + 5)) - 1;
    lt_mc.tm_year  = static_cast<int>(mem.read16(0x00100500u + 0x08u + 6)) - 1900;
    lt_mc.tm_isdst = -1;
    std::time_t mc_tt = std::mktime(&lt_mc);
    EXPECT_EQ(mc_tt >= file_before - 2 && mc_tt <= file_after + 2, true);

    fs::remove_all(test_dir, ec);
}

void test_force_crash_list_and_overlay_ui() {
    bfe::ForceCrashListData fc;

    // 1. Tab filtering counts: ALL=21, MELEE=11 (0..10), SHOT=10 (11..20)
    EXPECT_EQ(fc.tab_ids(bfe::ForceCrashTab::ALL).size(), 21u);
    EXPECT_EQ(fc.tab_ids(bfe::ForceCrashTab::MELEE).size(), 11u);
    EXPECT_EQ(fc.tab_ids(bfe::ForceCrashTab::SHOT).size(), 10u);

    // 2. 2-column grid navigation (row-major: (0,1), (2,3), ..., (20))
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::ALL, 0, 1, 0), 1);
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::ALL, 1, -1, 0), 0);
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::ALL, 0, 0, 1), 2);
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::ALL, 0, 0, -1), 20);  // wrap to last row col 0
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::ALL, 20, 1, 0), 19);  // odd last row right -> prev row col 1
    EXPECT_EQ(fc.navigate(bfe::ForceCrashTab::SHOT, 11, 1, 0), 12);
    EXPECT_EQ(fc.clamp_selection(bfe::ForceCrashTab::SHOT, 0), 11);

    // 3. Runtime snapshot reading from EE RAM (Owned / Developing / Available [save==2 & sys_unlock] / Locked)
    bfe::EeMemory mem;
    uint8_t* ram = mem.main_ram();
    // Set dev_mgr pointer -> developing waza 192 + 3 (fc_id 3 = Mega Boost Upper)
    const uint32_t kFakeMgr = 0x00500000u;
    const int32_t  kDevWaza = bfe::kForceCrashWazaBase + 3;
    std::memcpy(ram + bfe::kForceCrashDevMgrPtrAddr, &kFakeMgr, 4);
    std::memcpy(ram + kFakeMgr + 10076u, &kDevWaza, 4);

    // fc 0 (Cannon Breaker): Owned (raw_st = 5)
    ram[bfe::kForceCrashStatusArrayAddr + 0u * 24u] = 5;
    // fc 1 (T.K.O): Owned (raw_st = 5) + sys_unlocked
    ram[bfe::kForceCrashStatusArrayAddr + 1u * 24u] = 5;
    ram[bfe::kForceCrashSysUnlockAddr + 1u] = 1;
    // fc 2 (Gekkashou): Available via current save (raw_st = 2)
    ram[bfe::kForceCrashStatusArrayAddr + 2u * 24u] = 2;
    // fc 3 (Mega Boost Upper): Developing (dev_mgr + 10076 == 195)
    ram[bfe::kForceCrashStatusArrayAddr + 3u * 24u] = 2;
    ram[bfe::kForceCrashSysUnlockAddr + 3u] = 1;
    // fc 11 (Genocide Shotgun): Available via system save unlock flag alone (raw_st = 1, sys = 1)
    ram[bfe::kForceCrashStatusArrayAddr + 11u * 24u] = 1;
    ram[bfe::kForceCrashSysUnlockAddr + 11u] = 1;
    // fc 12: Locked (raw_st = 1, sys = 0)
    ram[bfe::kForceCrashStatusArrayAddr + 12u * 24u] = 1;

    bfe::ForceCrashSnapshot snap;
    fc.read_runtime_snapshot(&mem, snap);
    EXPECT_EQ(snap.developing_id, 3);
    EXPECT_EQ(snap.owned_count, 2);
    EXPECT_EQ(snap.available_count, 2); // fc 2 and fc 11
    EXPECT_EQ(snap.sys_unlocked_count, 4); // fc 0 (initial), fc 1, fc 3, fc 11
    EXPECT_EQ(snap.status[0].state == bfe::ForceCrashState::Owned, true);
    EXPECT_EQ(snap.status[1].state == bfe::ForceCrashState::Owned, true);
    EXPECT_EQ(snap.status[2].state == bfe::ForceCrashState::Available, true);
    EXPECT_EQ(snap.status[3].state == bfe::ForceCrashState::Developing, true);
    EXPECT_EQ(snap.status[11].state == bfe::ForceCrashState::Available, true);
    EXPECT_EQ(snap.status[11].sys_unlocked, true);
    EXPECT_EQ(snap.status[12].state == bfe::ForceCrashState::Locked, true);

    // 4. Real disc asset load & preview PNG render (when assets/disc is present)
    if (std::filesystem::exists("assets/disc/GOTF.MRG") &&
        std::filesystem::exists("assets/disc/SLPM_659.04")) {
        bfe::DiscFs disc;
        EXPECT_EQ(disc.mount("assets/disc"), true);
        bfe::EeMemory real_mem;
        uint32_t entry = 0;
        EXPECT_EQ(real_mem.load_elf("assets/disc/SLPM_659.04", &entry), true);

        bfe::GotfSmallFont font;
        EXPECT_EQ(font.load(&disc, &real_mem), true);

        bfe::ForceCrashListData real_fc;
        EXPECT_EQ(real_fc.load_from_disc(&disc), true);
        EXPECT_EQ(real_fc.is_loaded(), true);
        EXPECT_EQ(real_fc.entry(0).is_shot, false);
        EXPECT_EQ(real_fc.entry(10).is_shot, false);
        EXPECT_EQ(real_fc.entry(11).is_shot, true);
        EXPECT_EQ(real_fc.entry(20).is_shot, true);
        EXPECT_EQ(real_fc.entry(0).heat, 130);

        // Render preview PNG with mixed Owned/Developing/Available/Locked states
        bfe::OverlayMenuState ov{};
        ov.fc_list_open = true;
        ov.fc_tab = static_cast<int>(bfe::ForceCrashTab::ALL);
        ov.fc_selected_id = 5; // Imperial Final (90s nuclear reactor virus battle)
        ov.fc_snapshot = snap;

        std::vector<uint32_t> rgba;
        bfe::OverlayUiCanvas::render_force_crash_list(ov, real_fc, font, rgba);
        EXPECT_EQ(rgba.size(), static_cast<size_t>(bfe::OverlayUiCanvas::kChartW * bfe::OverlayUiCanvas::kChartH));
        EXPECT_EQ(bfe::write_rgba8_png("logs/fc_list_preview.png",
                                       bfe::OverlayUiCanvas::kChartW,
                                       bfe::OverlayUiCanvas::kChartH,
                                       reinterpret_cast<const uint8_t*>(rgba.data())), true);
    }
}

void test_battle_multi_enemy_perf_optimizations() {
    // 1. Verify native H3D draw-list push/pop (0x00254270 / 0x00254400),
    //    DMA packet commit (0x001ef380), and vertex emit/flush (0x001f22f0 / 0x001f2010)
    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;
    bfe::HleConfig cfg{};
    bfe::hle_init(cfg);

    const uint32_t h3d_ctx  = 0x00400000u;
    const uint32_t pkt_mgr  = h3d_ctx + 288u;
    const uint32_t draw_lst = h3d_ctx + 13760u;
    const uint32_t dma_buf0 = 0x00420000u;
    const uint32_t lst_pool = 0x00440000u;
    const uint32_t dma_obj  = 0x00450000u;
    const uint32_t vtx_in   = 0x00451000u;

    // Setup pkt_mgr: buf_idx=0, used_qwc=0, start_ptr=dma_buf0, base[0]=dma_buf0
    mem.write32(pkt_mgr + 0u, 0u);
    mem.write32(pkt_mgr + 8u, 0u);
    mem.write32(pkt_mgr + 12u, dma_buf0);
    mem.write32(pkt_mgr + 16u, dma_buf0);

    // Setup draw_lst: node_sz=16, cur_alloc=lst_pool, end_alloc=lst_pool+4096, head=0, cnt=0
    mem.write32(draw_lst + 4u, 16u);
    mem.write32(draw_lst + 20u, lst_pool);
    mem.write32(draw_lst + 24u, lst_pool + 4096u);
    mem.write32(draw_lst + 28u, 0u);
    mem.write32(draw_lst + 36u, 0u);

    // Setup dma_obj for textured vertex emission
    mem.write32(dma_obj + 32u, 1u);             // enabled
    mem.write32(dma_obj + 36u, 0x3F800000u);    // z = 1.0f
    mem.write8 (dma_obj + 40u, 1u);             // col_flag = 1 (MSCAL 0x14)
    mem.write32(dma_obj + 44u, 0u);             // vtx_count = 0
    mem.write32(dma_obj + 48u, 0u);             // mode
    mem.write32(dma_obj + 52u, dma_buf0);       // pkt_start
    mem.write32(dma_obj + 56u, dma_buf0 + 32u); // cur_ptr (after 2-qword header)
    mem.write32(dma_obj + 112u, h3d_ctx);       // h3d_ctx

    auto write_f = [&](uint32_t addr, float v) {
        uint32_t u = 0; std::memcpy(&u, &v, 4); mem.write32(addr, u);
    };
    for (int i = 0; i < 4; ++i) {
        write_f(vtx_in + 0u,  10.0f * static_cast<float>(i));
        write_f(vtx_in + 4u,  20.0f * static_cast<float>(i));
        write_f(vtx_in + 16u, 128.0f);
        write_f(vtx_in + 20u, 64.0f);
        write_f(vtx_in + 24u, 32.0f);
        write_f(vtx_in + 28u, 128.0f);
        write_f(vtx_in + 32u, 0.25f * static_cast<float>(i));
        write_f(vtx_in + 36u, 0.50f);
        ctx.set_u32(4, dma_obj);
        ctx.set_u32(5, vtx_in);
        EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f22f0u), true);
    }
    EXPECT_EQ(mem.read32(dma_obj + 44u), 4u);
    EXPECT_EQ(mem.read32(dma_obj + 48u), 20u);
    EXPECT_EQ(mem.read32(dma_obj + 56u), dma_buf0 + 32u + 4u * 48u);

    // Flush vertex packet -> commits DMA packet & pushes to draw_lst
    ctx.set_u32(4, dma_obj);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x001f2010u), true);
    EXPECT_EQ(mem.read32(dma_obj + 32u), 0u);
    EXPECT_EQ(mem.read32(dma_buf0 + 0u), 0x10000000u | 13u); // qwc = ((224)>>4)-1 = 13
    EXPECT_EQ(mem.read32(dma_buf0 + 16u), 4u);               // vtx_count = 4
    EXPECT_EQ(mem.read32(dma_buf0 + 224u + 12u), 0x14000014u); // MSCAL 0x14
    EXPECT_EQ(mem.read32(dma_buf0 + 240u + 0u),  0x60000000u); // DMA RET
    EXPECT_EQ(mem.read32(pkt_mgr + 8u), 16u);                  // 256 bytes = 16 qwords committed
    EXPECT_EQ(mem.read32(draw_lst + 36u), 1u);                 // 1 item in draw list

    // Push two more items and verify pop order (FIFO: oldest at head->next popped first)
    ctx.set_u32(4, draw_lst); ctx.set_u32(5, 0xAAA0u); ctx.f[12].f = 1.0f;
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00254270u), true);
    ctx.set_u32(4, draw_lst); ctx.set_u32(5, 0xBBB0u); ctx.f[12].f = 2.0f;
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00254270u), true);
    EXPECT_EQ(mem.read32(draw_lst + 36u), 3u);

    ctx.set_u32(4, draw_lst);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00254400u), true);
    EXPECT_EQ(ctx.u32(2), dma_buf0);
    ctx.set_u32(4, draw_lst);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00254400u), true);
    EXPECT_EQ(ctx.u32(2), 0xAAA0u);
    ctx.set_u32(4, draw_lst);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x00254400u), true);
    EXPECT_EQ(ctx.u32(2), 0xBBB0u);
    EXPECT_EQ(mem.read32(draw_lst + 36u), 0u);

    // 2. Verify AudioMixer SE PCM cache hits on repeated plays without corrupting output
    bfe::AudioMixer mixer;
    mixer.init(false);
    // Synthesize minimal 1-entry SE.MSH (+8: count, +0x0C: {size, flags, offset, sample_rate})
    std::vector<uint8_t> msh(32, 0);
    uint32_t msh_cnt = 1u, msh_sz = 32u, msh_flags = 0u, msh_off = 0u, msh_rate = 22050u;
    std::memcpy(msh.data() + 8,  &msh_cnt,  4);
    std::memcpy(msh.data() + 12, &msh_sz,   4);
    std::memcpy(msh.data() + 16, &msh_flags, 4);
    std::memcpy(msh.data() + 20, &msh_off,  4);
    std::memcpy(msh.data() + 24, &msh_rate, 4);
    std::vector<uint8_t> msb(32, 0);
    msb[0] = 0x10; msb[1] = 0x00;
    for (int i = 2; i < 16; ++i) msb[i] = 0x35;
    msb[16] = 0x00; msb[17] = 0x07; // EOS
    EXPECT_EQ(mixer.load_se_bank_memory(msh, std::move(msb)), true);
    mixer.play_se(0, 1.0f, 0.0f, 1, 22050);
    std::vector<int16_t> out1(512, 0), out2(512, 0);
    mixer.mix_frames(out1.data(), 256);
    mixer.stop_se_voice(1);
    // Second play hits SE PCM cache
    mixer.play_se(0, 1.0f, 0.0f, 1, 22050);
    mixer.mix_frames(out2.data(), 256);
    EXPECT_EQ(out1 == out2, true);
    bool any_nz = false;
    for (int16_t s : out2) if (s != 0) { any_nz = true; break; }
    EXPECT_EQ(any_nz, true);
    mixer.shutdown();
}

struct RecordedFcGlowSprite {
    int32_t tex_id = -1;
    int32_t x = 0, y = 0;
    uint32_t blend = 0;
    int16_t u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    float a = 0.0f, r = 0.0f, g = 0.0f, b = 0.0f;
};
std::vector<RecordedFcGlowSprite> g_test_fc_glow_sprites;
float g_test_fc_cur_a = 0.0f, g_test_fc_cur_r = 0.0f, g_test_fc_cur_g = 0.0f, g_test_fc_cur_b = 0.0f;
int g_test_fc_reset_count = 0;
int g_test_fc_scale_count = 0;

void test_mock_set_color(bfe::CpuContext& ctx) {
    g_test_fc_cur_a = ctx.f[12].f;
    g_test_fc_cur_r = ctx.f[13].f;
    g_test_fc_cur_g = ctx.f[14].f;
    g_test_fc_cur_b = ctx.f[15].f;
}
void test_mock_reset_color(bfe::CpuContext&) {
    ++g_test_fc_reset_count;
}
void test_mock_set_scale(bfe::CpuContext&) {
    ++g_test_fc_scale_count;
}
void test_mock_draw_sprite(bfe::CpuContext& ctx) {
    RecordedFcGlowSprite rec;
    rec.tex_id = ctx.s32(4);
    rec.x = ctx.s32(5);
    rec.y = ctx.s32(6);
    rec.blend = ctx.u32(9);
    const uint32_t rect_ptr = ctx.u32(8);
    if (ctx.mem && rect_ptr + 8u <= bfe::EeMemory::MAIN_RAM_SIZE) {
        rec.u0 = static_cast<int16_t>(ctx.mem->read16(rect_ptr + 0u));
        rec.v0 = static_cast<int16_t>(ctx.mem->read16(rect_ptr + 2u));
        rec.u1 = static_cast<int16_t>(ctx.mem->read16(rect_ptr + 4u));
        rec.v1 = static_cast<int16_t>(ctx.mem->read16(rect_ptr + 6u));
    }
    rec.a = g_test_fc_cur_a;
    rec.r = g_test_fc_cur_r;
    rec.g = g_test_fc_cur_g;
    rec.b = g_test_fc_cur_b;
    g_test_fc_glow_sprites.push_back(rec);
}

void test_battle_fc_gauge_full_glow() {
    // 1. Pulse waveform bounds and periodicity (36-frame smooth pulse in [0.25, 1.0])
    EXPECT_EQ(std::fabs(bfe::compute_fc_gauge_glow_pulse(0) - 0.25f) < 1e-4f, true);
    EXPECT_EQ(std::fabs(bfe::compute_fc_gauge_glow_pulse(18) - 1.00f) < 1e-4f, true);
    EXPECT_EQ(std::fabs(bfe::compute_fc_gauge_glow_pulse(36) - 0.25f) < 1e-4f, true);
    for (uint64_t f = 0; f < 72; ++f) {
        float p = bfe::compute_fc_gauge_glow_pulse(f);
        EXPECT_EQ(p >= 0.249f && p <= 1.001f, true);
    }

    // 2. Guest memory readout & invalid pointer safety
    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;
    bfe::HleConfig cfg;
    cfg.max_vsync = 0; // unlimited so hle_notify_vsync() does not exit(0) at default 10
    bfe::hle_init(cfg);

    // Gauge texture table entry: idx = 3 -> entry = 0x00285b08 + 3*44, tex_id = 42
    mem.write32(0x0030fe78u, 3u);
    mem.write16(0x00285b08u + 3u * 44u + 2u, static_cast<uint16_t>(42));
    EXPECT_EQ(bfe::read_battle_gauge_tex_id(&mem), 42);

    constexpr uint32_t kGaugeObj = 0x00400100u;
    constexpr uint32_t kGdata    = 0x00400200u;
    constexpr uint32_t kUnitObj  = 0x00400300u;
    constexpr uint32_t kUdata    = 0x00400400u;
    constexpr uint32_t kInitSp   = 0x01ff0000u;
    mem.write32(kGaugeObj + 56u, kGdata);
    mem.write32(kGdata + 0u, 4u);    // ally X
    mem.write32(kGdata + 4u, 436u);  // slot 0 Y
    mem.write32(kGdata + 40u, kUnitObj);
    mem.write32(kUnitObj + 56u, kUdata);
    mem.write16(kUdata + 58u, static_cast<uint16_t>(9999));

    int32_t gx = 0, gy = 0;
    int16_t fc_val = 0;
    EXPECT_EQ(bfe::read_battle_gauge_fc_info(&mem, 0u, gx, gy, fc_val), false);
    EXPECT_EQ(bfe::read_battle_gauge_fc_info(&mem, kGaugeObj, gx, gy, fc_val), true);
    EXPECT_EQ(gx, 4);
    EXPECT_EQ(gy, 436);
    EXPECT_EQ(fc_val, 9999);

    // 3. Hook invocation: no glow when FC < 10000; 5 shape-fitted additive sprites (4x 1px halo + 1x core) when FC == 10000
    bfe::register_hle_hook(0x0010b6b8u, test_mock_set_color, "mock_set_color");
    bfe::register_hle_hook(0x0010b780u, test_mock_reset_color, "mock_reset_color");
    bfe::register_hle_hook(0x0010bfb0u, test_mock_set_scale, "mock_set_scale");
    bfe::register_hle_hook(0x0011d078u, test_mock_draw_sprite, "mock_draw_sprite");

    g_test_fc_glow_sprites.clear();
    g_test_fc_reset_count = 0;
    g_test_fc_scale_count = 0;
    for (int i = 0; i < 18; ++i) bfe::hle_notify_vsync(0); // vsync_count == 18 -> peak pulse = 1.0
    ctx.set_u32(29, kInitSp);
    ctx.set_u32(4, kGaugeObj);
    ctx.set_u64(31, 0x00123456ull);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0019fea0u), true);
    EXPECT_EQ(g_test_fc_glow_sprites.size(), static_cast<size_t>(0));
    EXPECT_EQ(g_test_fc_reset_count, 0);
    EXPECT_EQ(ctx.u32(29), kInitSp);
    EXPECT_EQ(ctx.u64(31), 0x00123456ull);

    // Ally full FC (10000) at X=4, Y=436 -> FC sprite origin (173, 440), UV {244, 336, 255, 368}
    mem.write16(kUdata + 58u, static_cast<uint16_t>(10000));
    ctx.set_u32(29, kInitSp);
    ctx.set_u32(4, kGaugeObj);
    ctx.set_u64(31, 0x00123456ull);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0019fea0u), true);
    EXPECT_EQ(g_test_fc_glow_sprites.size(), static_cast<size_t>(5));
    EXPECT_EQ(g_test_fc_scale_count, 1);
    EXPECT_EQ(g_test_fc_reset_count, 1);
    EXPECT_EQ(ctx.u32(29), kInitSp);
    EXPECT_EQ(ctx.u64(31), 0x00123456ull);
    // 1px left halo
    EXPECT_EQ(g_test_fc_glow_sprites[0].tex_id, 42);
    EXPECT_EQ(g_test_fc_glow_sprites[0].x, 172);
    EXPECT_EQ(g_test_fc_glow_sprites[0].y, 440);
    EXPECT_EQ(g_test_fc_glow_sprites[0].u0, 244);
    EXPECT_EQ(g_test_fc_glow_sprites[0].v0, 336);
    EXPECT_EQ(g_test_fc_glow_sprites[0].u1, 255);
    EXPECT_EQ(g_test_fc_glow_sprites[0].v1, 368);
    EXPECT_EQ(g_test_fc_glow_sprites[0].blend, 1u);
    EXPECT_EQ(g_test_fc_glow_sprites[0].a > 0.13f && g_test_fc_glow_sprites[0].a < 0.15f, true);
    // Core sprite at exact FC bar position (173, 440)
    EXPECT_EQ(g_test_fc_glow_sprites[4].x, 173);
    EXPECT_EQ(g_test_fc_glow_sprites[4].y, 440);
    EXPECT_EQ(g_test_fc_glow_sprites[4].blend, 1u);
    EXPECT_EQ(g_test_fc_glow_sprites[4].a > 0.84f && g_test_fc_glow_sprites[4].a < 0.86f, true);

    // Enemy full FC (10000) at widescreen right-aligned X=660, Y=392 -> FC sprite origin (829, 396)
    g_test_fc_glow_sprites.clear();
    mem.write32(kGdata + 0u, 660u);
    mem.write32(kGdata + 4u, 392u);
    for (int i = 0; i < 18; ++i) bfe::hle_notify_vsync(0); // vsync_count == 36 -> min pulse = 0.25
    ctx.set_u32(29, kInitSp);
    ctx.set_u32(4, kGaugeObj);
    EXPECT_EQ(bfe::try_invoke_hle(ctx, 0x0019fea0u), true);
    EXPECT_EQ(g_test_fc_glow_sprites.size(), static_cast<size_t>(5));
    EXPECT_EQ(g_test_fc_glow_sprites[4].x, 829);
    EXPECT_EQ(g_test_fc_glow_sprites[4].y, 396);
    EXPECT_EQ(g_test_fc_glow_sprites[4].a > 0.21f && g_test_fc_glow_sprites[4].a < 0.22f, true);

    bfe::register_hle_hook(0x0010b6b8u, nullptr, nullptr);
    bfe::register_hle_hook(0x0010b780u, nullptr, nullptr);
    bfe::register_hle_hook(0x0010bfb0u, nullptr, nullptr);
    bfe::register_hle_hook(0x0011d078u, nullptr, nullptr);
}

} // namespace

int main() {
    std::printf("Running BALDR FORCE EXE R5900 CPU & Recompiler Unit Tests...\n");
    run_test("gpr128_upper_lower_and_zero", test_gpr128_upper_lower_and_zero);
    run_test("memory_endian_and_unaligned", test_memory_endian_and_unaligned);
    run_test("arithmetic_mult_div", test_arithmetic_mult_div);
#if defined(BFE_HAS_TEST_SNIPPETS) && BFE_HAS_TEST_SNIPPETS
    run_test("recompiled_delay_slot_and_branches", test_recompiled_delay_slot_and_branches);
    run_test("recompiled_qword_and_fpu", test_recompiled_qword_and_fpu);
#else
    std::fprintf(stderr, "  [WARN] BFE_HAS_TEST_SNIPPETS is 0; run scripts/translate.sh first.\n");
    ++g_failed;
#endif
    run_test("audio_adx_and_vag_decoders", test_audio_adx_and_vag_decoders);
    run_test("audio_ahx_decoder", test_audio_ahx_decoder);
    run_test("libmc_save_load_roundtrip", test_libmc_save_load_roundtrip);
    run_test("disc_fs_iso9660", test_disc_fs_iso9660);
    run_test("gs_psmt4_and_clut_points", test_gs_psmt4_and_clut_points);
    run_test("vu1_column_strip_merge_and_sprite", test_vu1_column_strip_merge_and_sprite);
    run_test("gs_multislot_lazy_hwreg_no_flush", test_gs_multislot_lazy_hwreg_no_flush);
    run_test("vblank_pacing_extra_vsyncs", test_vblank_pacing_extra_vsyncs);
    run_test("pss_mpeg2_movie_decode", test_pss_mpeg2_movie_decode);
    run_test("cstream_play_se_hook", test_cstream_play_se_hook);
    run_test("mpeg2_yuv420_field_separation", test_mpeg2_yuv420_field_separation);
    run_test("app_config_and_ui_controller", test_app_config_and_ui_controller);
    run_test("adv_touch_gestures", test_adv_touch_gestures);
    run_test("display_transform_and_wallpaper", test_display_transform_and_wallpaper);
    run_test("adv_scene_detection_continuity", test_adv_scene_detection_continuity);
    run_test("adv_stand_4_3_and_event_battle_wide", test_adv_stand_4_3_and_event_battle_wide);
    run_test("empty_vsync_frame_preserves_display", test_empty_vsync_frame_preserves_display);
    run_test("battle_pause_filter_widescreen_expansion", test_battle_pause_filter_widescreen_expansion);
    run_test("battle_open_combat_centering", test_battle_open_combat_centering);
    run_test("adv_logout_voice_message_centering", test_adv_logout_voice_message_centering);
    run_test("adv_rewind_and_backlog_jump", test_adv_rewind_and_backlog_jump);
    run_test("adv_voice_continue", test_adv_voice_continue);
    run_test("adv_face_dst_alpha_and_battle_bg_tag", test_adv_face_dst_alpha_and_battle_bg_tag);
    run_test("weapon_dev_chart_and_gotf_font", test_weapon_dev_chart_and_gotf_font);
    run_test("adv_cross_route_read_skip", test_adv_cross_route_read_skip);
    run_test("boot_logo_skip_fast_save_and_dive_wide", test_boot_logo_skip_fast_save_and_dive_wide);
    run_test("event_battle_cg_overlay_16_9", test_event_battle_cg_overlay_16_9);
    run_test("adv_turbo_jump", test_adv_turbo_jump);
    run_test("event_battle_camera_clamp_widescreen", test_event_battle_camera_clamp_widescreen);
    run_test("audio_adxt_stop_and_destroy_frees_memory", test_audio_adxt_stop_and_destroy_frees_memory);
    run_test("quad_spatial_matcher_chapter_title", test_quad_spatial_matcher_chapter_title);
    run_test("rtc_clock_and_mc_timestamps", test_rtc_clock_and_mc_timestamps);
    run_test("force_crash_list_and_overlay_ui", test_force_crash_list_and_overlay_ui);
    run_test("battle_multi_enemy_perf_optimizations", test_battle_multi_enemy_perf_optimizations);
    run_test("battle_fc_gauge_full_glow", test_battle_fc_gauge_full_glow);
    std::printf("Results: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
