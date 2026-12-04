#include "cpu_context.h"
#include "memory.h"
#include "recomp_runtime.h"
#include "audio_mixer.h"
#include "disc_fs.h"
#include "mc_hle.h"
#include "input.h"
#include "app_config.h"
#include "touch_controller.h"
#include "gs_state.h"
#include "vif1_vu1.h"
#include "renderer.h"
#include "display_transform.h"
#include "overlay_ui.h"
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
        cfg.wallpaper_path = "ux0:/data/baldrforce/wallpaper.png";
        EXPECT_EQ(cfg.save(cfg_path), true);

        bfe::AppConfig loaded;
        EXPECT_EQ(loaded.load(cfg_path), true);
        EXPECT_EQ(loaded.adv_display_mode == bfe::AdvDisplayMode::WIDE_16_9, true);
        EXPECT_EQ(loaded.touch_enabled, false);
        EXPECT_EQ(loaded.battle_widescreen, true);
        EXPECT_EQ(loaded.wallpaper_enabled, false);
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
    // Close menu with CROSS
    EXPECT_EQ(ui.process_pad_input(0), 0u);
    EXPECT_EQ(ui.process_pad_input(bfe::PS2_BTN_CROSS), 0u);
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
    std::printf("Results: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
