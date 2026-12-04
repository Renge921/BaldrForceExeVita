#include "cpu_context.h"
#include <cstring>

namespace bfe {

void CpuContext::reset() {
    std::memset(r, 0, sizeof(r));
    std::memset(&hi, 0, sizeof(hi));
    std::memset(&lo, 0, sizeof(lo));
    sa = 0;
    pc = 0;
    std::memset(f, 0, sizeof(f));
    f_acc.u = 0;
    fcr0 = 0x00002E00;
    fcr31 = 0;
    std::memset(vf, 0, sizeof(vf));
    vf[0] = {0.0f, 0.0f, 0.0f, 1.0f}; // VU0 vf00 constant (0, 0, 0, 1)
    std::memset(vi, 0, sizeof(vi));
    vu0_acc = {0.0f, 0.0f, 0.0f, 0.0f};
    vu0_q = 1.0f;
    vu0_p = 0.0f;
    vu0_i = 0.0f;
    halted = false;
}

} // namespace bfe
