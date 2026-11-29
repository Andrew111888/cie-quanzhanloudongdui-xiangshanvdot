#include "VExuBlock_2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <random>
#include <stdexcept>
#include <string>

using Words = std::array<uint32_t, 4>;
constexpr unsigned vmul = 0x060;
constexpr unsigned vdot4_acc = 0x104;
constexpr unsigned vdot4_init = 0x105;
constexpr unsigned vdot4_high = 0x106;
constexpr unsigned vdot_grouped = 0x107;
constexpr unsigned vdot4_full_group = 0x108;

struct Request {
    unsigned op, rob, seq, dest;
    bool illegal;
    unsigned vl = 16, sew = 0, lmul = 0, uop = 0, vstart = 0;
    bool vm = true;
    Words lhs{}, rhs{}, old{}, result{};
    Words mask{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
};

struct Redirect {
    unsigned rob;
    bool self;

    bool kills(unsigned index) const {
        return (self && index == rob) ||
               (((index >> 6) != (rob >> 6)) != ((index & 63) > (rob & 63)));
    }
};

class Check {
    VerilatedContext context;
    VExuBlock_2 dut{&context};
    std::mt19937 random{351790u};
    unsigned cycle = 0;
    struct Due {
        unsigned cycle;
        Request request;
    };
    std::deque<Due> pending;

    void require(bool condition, const char *what) const {
        if (!condition) throw std::runtime_error("cycle " + std::to_string(cycle) + " " + what);
    }

    void clock() {
        dut.clock = 1;
        dut.eval();
        dut.clock = 0;
        dut.eval();
        ++cycle;
    }

public:
    unsigned accepted = 0, written = 0, killed = 0, exceptions = 0;

    explicit Check(unsigned fault) {
#ifdef PARENT_FAULTS
        dut.test_fault = fault;
#else
        require(fault == 0, "fault port absent");
#endif
        dut.clock = 0;
        dut.io_in_0_0_valid = 0;
        dut.io_in_0_1_valid = 0;
        dut.io_in_1_0_valid = 0;
        dut.io_in_1_1_valid = 0;
        dut.io_in_2_0_valid = 0;
        dut.io_flush_valid = 0;
        dut.io_in_0_0_bits_fuType = 1ull << 21;
        dut.io_in_0_0_bits_vecWen = 1;
        dut.io_in_0_0_bits_vpu_vm = 1;
        dut.io_in_0_0_bits_vpu_vma = 1;
        dut.io_in_0_0_bits_vpu_vta = 1;
        dut.reset = 1;
        dut.eval();
        for (unsigned n = 0; n < 3; ++n) clock();
        dut.reset = 0;
    }

    Request make(unsigned op, unsigned rob, unsigned seq, bool illegal = false) {
        Request request{op, rob, seq, (seq * 7 + 5) & 255, illegal};
        for (unsigned w = 0; w < 4; ++w) {
            request.lhs[w] = random();
            request.rhs[w] = random();
            request.old[w] = random();
        }
        if (op == vdot_grouped) {
            request.sew = (seq / 5) & 1;
            request.lmul = (seq / 10) & 3;
            request.uop = random() % (1u << request.lmul);
            request.vm = (seq / 40) & 1;
            request.vstart = illegal ? 1 : 0;
            const unsigned elements = 16 >> request.sew;
            const unsigned vlmax = elements << request.lmul;
            request.vl = seq % 3 ? random() % (vlmax + 1) : 0;
            for (auto &word : request.mask) word = random();
            if (!request.vl) {
                request.result = request.old;
                return request;
            }
            for (unsigned i = 0; i < elements; ++i) {
                const unsigned index = request.uop * elements + i;
                const bool enabled = request.vm || ((request.mask[index / 32] >> (index % 32)) & 1);
                if (index >= request.vl || !enabled) continue;
                const unsigned width = 8 << request.sew;
                const unsigned bit = i * width;
                const auto a = request.lhs[bit / 32] >> (bit % 32);
                const auto b = request.rhs[bit / 32] >> (bit % 32);
                const int32_t lhs = request.sew ? int32_t(int16_t(a)) : int32_t(int8_t(a));
                const int32_t rhs = request.sew ? int32_t(int16_t(b)) : int32_t(int8_t(b));
                request.result[4 * i / elements] += uint32_t(lhs * rhs);
            }
            return request;
        }
        if (illegal) request.vl = 15;
        if (op == vdot4_full_group) {
            for (unsigned i = 0; i < 32; ++i) {
                const auto &activation = i < 16 ? request.lhs : request.old;
                const int a = int8_t(activation[(i % 16) / 4] >> (8 * (i % 4)));
                const int b = (request.rhs[i / 8] >> (4 * (i % 8))) & 15;
                request.result[0] += uint32_t(a * ((b ^ 8) - 8));
            }
            return request;
        }
        if (op == vdot4_acc || op == vdot4_high) {
            request.result[0] = request.old[0];
            request.result[1] = request.old[1];
        }
        for (unsigned i = 0; i < 16; ++i) {
            const int a = int8_t(request.lhs[i / 4] >> (8 * (i % 4)));
            if (op == vmul) {
                const int b = int8_t(request.rhs[i / 4] >> (8 * (i % 4)));
                request.result[i / 4] |= uint32_t(uint8_t(a * b)) << (8 * (i % 4));
            } else {
                const unsigned half = op == vdot4_high ? 2 : 0;
                const int nibble = (request.rhs[half + i / 8] >> (4 * (i % 8))) & 15;
                request.result[i / 8] += uint32_t(a * ((nibble ^ 8) - 8));
            }
        }
        return request;
    }

    void tick(const Request *request = nullptr, const Redirect *redirect = nullptr) {
        dut.io_flush_valid = redirect != nullptr;
        dut.io_flush_bits_robIdx_flag = redirect ? redirect->rob >> 6 : 0;
        dut.io_flush_bits_robIdx_value = redirect ? redirect->rob & 63 : 0;
        dut.io_flush_bits_level = redirect && redirect->self;
        dut.io_in_0_0_valid = request != nullptr;
        if (request) {
            dut.io_in_0_0_bits_fuOpType = request->op;
            dut.io_in_0_0_bits_robIdx_value = request->rob & 63;
            dut.io_in_0_0_bits_robIdx_flag = request->rob >> 6;
            dut.io_in_0_0_bits_pdest = request->dest;
            dut.io_in_0_0_bits_debug_seqNum_seqNum = request->seq;
            dut.io_in_0_0_bits_vpu_vsew = request->sew;
            dut.io_in_0_0_bits_vpu_vlmul = request->lmul;
            dut.io_in_0_0_bits_vpu_vuopIdx = request->uop;
            dut.io_in_0_0_bits_vpu_vstart = request->vstart;
            dut.io_in_0_0_bits_vpu_vm = request->vm;
            for (unsigned w = 0; w < 4; ++w) {
                dut.io_in_0_0_bits_src_0[w] = request->lhs[w];
                dut.io_in_0_0_bits_src_1[w] = request->rhs[w];
                dut.io_in_0_0_bits_src_2[w] = request->old[w];
                dut.io_in_0_0_bits_src_3[w] = request->mask[w];
                dut.io_in_0_0_bits_src_4[w] = w == 0 ? request->vl : 0;
            }
        }
        dut.eval();
        const bool due = !pending.empty() && pending.front().cycle == cycle;
        require(bool(dut.io_out_0_0_valid) == due, "unexpected writeback valid");
        if (due) {
            const auto &result = pending.front().request;
            require(dut.io_out_0_0_bits_robIdx_value == (result.rob & 63) &&
                    dut.io_out_0_0_bits_robIdx_flag == (result.rob >> 6) &&
                    dut.io_out_0_0_bits_debug_seqNum_seqNum == result.seq &&
                    dut.io_out_0_0_bits_pdest == result.dest, "incorrect writeback identity");
            require(dut.io_out_0_0_bits_vecWen &&
                    bool(dut.io_out_0_0_bits_exceptionVec_2) == result.illegal,
                    "incorrect writeback control");
            if (!result.illegal) {
                for (unsigned w = 0; w < 4; ++w)
                    require(dut.io_out_0_0_bits_data_0[w] == result.result[w], "incorrect writeback data");
            }
            exceptions += result.illegal;
            pending.pop_front();
            ++written;
        }
        if (request) {
            require(dut.io_in_0_0_ready, "fixed-latency input was blocked");
            pending.push_back({cycle + 2, *request});
            ++accepted;
        }
        if (redirect) {
            auto it = pending.begin();
            while (it != pending.end()) {
                if (redirect->kills(it->request.rob)) {
                    it = pending.erase(it);
                    ++killed;
                } else {
                    ++it;
                }
            }
        }
        clock();
    }
};

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        const std::string mode = argv[1];
        const bool full_group = mode == "full-group";
        const bool grouped = mode == "grouped" || full_group;
        const bool extended = mode == "extended" || grouped;
        Check check(std::stoul(argv[2]));
        const std::array<unsigned, 6> ops{vdot4_acc, vmul, extended ? vdot4_init : vdot4_acc,
            extended ? vdot4_high : vmul, vdot_grouped, vdot4_full_group};
        const unsigned op_count = 4 + grouped + full_group;
        for (unsigned n = 0; n < 1024; ++n) {
            const unsigned op = ops[n % op_count];
            const auto request = check.make(op, n & 127, n, op != vmul && n % 17 == 0);
            check.tick(&request);
        }
        check.tick();
        check.tick();
        for (unsigned n = 0; n < 16; ++n) {
            const unsigned base = n % 2 ? 64 : 61;
            const auto older = check.make(vmul, base - 2, 1024 + 3 * n);
            const auto younger = check.make(ops[n % op_count], base + 1, 1025 + 3 * n);
            const auto older_input = check.make(vdot4_acc, base - 1, 1026 + 3 * n);
            const bool self = n % 4 == 0;
            const Redirect branch{self ? base + 1 : base, self};
            check.tick(&older);
            check.tick(&younger);
            check.tick(&older_input, &branch);
            check.tick();
            check.tick();
        }
        if (check.accepted != 1072 || check.killed != 16 || check.written != 1056 || !check.exceptions)
            throw std::runtime_error("incomplete parent test");
        std::printf("VDOT_PARENT_PASS accepted=%u killed=%u written=%u illegal=%u latency=2\n",
                    check.accepted, check.killed, check.written, check.exceptions);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
