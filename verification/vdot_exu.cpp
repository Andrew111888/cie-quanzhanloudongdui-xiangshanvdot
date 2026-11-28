// Test the generated XiangShan ExeUnit that instantiates the actual VIMacU.
#include "VExeUnit_13.h"
#include "verilated_vcd_c.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <string>

using Words = std::array<uint32_t, 4>;
constexpr unsigned vmul = 0x060;
constexpr unsigned vdot4_acc = 0x104;
constexpr uint64_t vimac = 1ull << 21;

struct Request {
    unsigned op, rob, pdest, seq;
    Words lhs{}, rhs{}, accumulator{}, result{};
};

static Request request(unsigned op, unsigned rob, unsigned seq) {
    Request req{op, rob, 32 + seq, seq};
    req.accumulator = {0x7ffffff0u + seq, 0x80000000u - seq, 0xdeadbeefu, 0xbad00cafu};
    if (op == vdot4_acc) {
        req.rhs[2] = 0xdec0de01;
        req.rhs[3] = 0xcafeba55;
        req.result[0] = req.accumulator[0];
        req.result[1] = req.accumulator[1];
    }
    for (unsigned i = 0; i < 16; ++i) {
        int a = static_cast<int>((71 * i + 13 * seq) % 256) - 128;
        int b = op == vdot4_acc ? static_cast<int>((5 * i + seq) % 16) - 8
                               : static_cast<int>((37 * i + 19 * seq) % 256) - 128;
        req.lhs[i / 4] |= (uint32_t(a) & 255) << (8 * (i % 4));
        if (op == vdot4_acc) {
            req.rhs[i / 8] |= (uint32_t(b) & 15) << (4 * (i % 8));
            req.result[i / 8] += uint32_t(a * b);
        } else {
            req.rhs[i / 4] |= (uint32_t(b) & 255) << (8 * (i % 4));
            req.result[i / 4] |= (uint32_t(a * b) & 255) << (8 * (i % 4));
        }
    }
    return req;
}

struct Redirect {
    unsigned rob;
    bool itself;
    bool kills(unsigned index) const {
        bool newer = ((index >> 6) != (rob >> 6)) != ((index & 63) > (rob & 63));
        return (itself && index == rob) || newer;
    }
};

struct Due {
    unsigned cycle;
    Request req;
};

class Test {
    VerilatedContext context;
    VExeUnit_13 dut{&context};
    VerilatedVcdC trace;
    unsigned cycle = 0;
    std::deque<Due> pending;

    void check(bool condition, const char *description) const {
        if (!condition) throw std::runtime_error("cycle " + std::to_string(cycle) + " " + description);
    }

    void check_result(const Request &req) const {
        check(dut.io_out_bits_robIdx_value == (req.rob & 63) && dut.io_out_bits_robIdx_flag == (req.rob >> 6),
              "incorrect output ROB index");
        check(dut.io_out_bits_pdest == req.pdest && dut.io_out_bits_debug_seqNum_seqNum == req.seq,
              "incorrect result tag");
        check(dut.io_out_bits_vecWen && !dut.io_out_bits_exceptionVec_2, "unexpected output control");
        for (unsigned w = 0; w < 4; ++w) {
            if (dut.io_out_bits_data_0[w] != req.result[w]) {
                std::fprintf(stderr, "op=%x pdest=%u word=%u actual=%08x expected=%08x\n",
                             req.op, req.pdest, w, dut.io_out_bits_data_0[w], req.result[w]);
                check(false, "value mismatch");
            }
        }
    }

    void drive(const Request *req, const Redirect *redirect, bool ready) {
        dut.clock = 0;
        dut.io_out_ready = ready;
        dut.io_flush_valid = redirect != nullptr;
        dut.io_flush_bits_robIdx_flag = redirect ? (redirect->rob >> 6) : 0;
        dut.io_flush_bits_robIdx_value = redirect ? (redirect->rob & 63) : 0;
        dut.io_flush_bits_level = redirect && redirect->itself;
        dut.io_in_valid = req != nullptr;
        dut.io_in_bits_fuOpType = req ? req->op : 0;
        if (req) {
            dut.io_in_bits_robIdx_flag = req->rob >> 6;
            dut.io_in_bits_robIdx_value = req->rob & 63;
            dut.io_in_bits_pdest = req->pdest;
            dut.io_in_bits_debug_seqNum_seqNum = req->seq;
            for (unsigned w = 0; w < 4; ++w) {
                dut.io_in_bits_src_0[w] = req->lhs[w];
                dut.io_in_bits_src_1[w] = req->rhs[w];
                dut.io_in_bits_src_2[w] = req->accumulator[w];
                dut.io_in_bits_src_3[w] = 0xffffffffu;
                dut.io_in_bits_src_4[w] = w == 0 ? 16 : 0;
            }
        }
        dut.eval();
        trace.dump(context.time());
    }

    void advance() {
        context.timeInc(5);
        dut.clock = 1;
        dut.eval();
        trace.dump(context.time());
        context.timeInc(5);
        ++cycle;
    }

public:
    unsigned accepted = 0, written = 0, killed = 0;

    explicit Test(const char *path) {
        context.traceEverOn(true);
        dut.trace(&trace, 3);
        trace.open(path);
        dut.io_in_bits_fuType = vimac;
        dut.io_in_bits_vpu_vm = 1;
        dut.io_in_bits_vpu_vta = 1;
        dut.io_in_bits_vpu_vma = 1;
        dut.io_in_bits_vecWen = 1;
        dut.reset = 1;
        for (unsigned i = 0; i < 3; ++i) {
            drive(nullptr, nullptr, true);
            advance();
        }
        dut.reset = 0;
    }

    ~Test() {
        dut.final();
        trace.close();
    }

    void tick(const Request *req = nullptr, const Redirect *redirect = nullptr) {
        drive(req, redirect, true);
        bool expected = !pending.empty() && pending.front().cycle == cycle;
        check(bool(dut.io_out_valid) == expected, "missing or unexpected output valid");
        if (expected) {
            check_result(pending.front().req);
            std::printf("WRITE cycle=%u rob=%u pdest=%u seq=%u\n", cycle, pending.front().req.rob,
                        pending.front().req.pdest, pending.front().req.seq);
            pending.pop_front();
            ++written;
        }
        if (req) {
            check(dut.io_in_ready, "fixed writeback-ready contract blocked an input");
            pending.push_back({cycle + 2, *req});
            std::printf("ACCEPT cycle=%u op=%03x rob=%u pdest=%u seq=%u\n", cycle, req->op, req->rob,
                        req->pdest, req->seq);
            ++accepted;
        }
        if (redirect) {
            for (auto entry = pending.begin(); entry != pending.end();) {
                if (redirect->kills(entry->req.rob)) {
                    std::printf("FLUSH cycle=%u rob=%u pdest=%u seq=%u\n", cycle, entry->req.rob,
                                entry->req.pdest, entry->req.seq);
                    entry = pending.erase(entry);
                    ++killed;
                } else {
                    ++entry;
                }
            }
        }
        advance();
    }

    void probe_unsupported_stall() {
        // ExuBlock_2 ties this port high. Deliberately violate that invariant.
        const auto dot = request(vdot4_acc, 35, 20);
        drive(&dot, nullptr, true);
        check(dut.io_in_ready, "stress probe input did not fire");
        advance();
        drive(nullptr, nullptr, true);
        advance();
        drive(nullptr, nullptr, false);
        check(dut.io_out_valid, "stress probe did not reach the writeback slot");
        check_result(dot);
        unsigned stalled_cycle = cycle;
        advance();
        drive(nullptr, nullptr, false);
        check(!dut.io_out_valid, "writeback behavior changed; re-evaluate the fixed-latency contract");
        advance();
        drive(nullptr, nullptr, true);
        check(!dut.io_out_valid, "unexpected replay after ready rises");
        advance();
        std::printf("EXU_STALL_OBSERVED valid_cycle=%u ready=0 held_next=0 replay=0\n", stalled_cycle);
    }
};

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s redirect.vcd stall.vcd\n", argv[0]);
        return 2;
    }
    try {
        {
            Test test(argv[1]);
            for (unsigned i = 0; i < 8; ++i) {
                auto req = request(i % 2 ? vmul : vdot4_acc, 2 + i, 1 + i);
                test.tick(&req);
            }
            test.tick();
            test.tick();
            auto younger = request(vdot4_acc, 21, 9);
            auto older = request(vmul, 19, 10);
            auto recovered = request(vdot4_acc, 22, 11);
            Redirect branch{20, false};
            test.tick(&younger);
            test.tick(&older, &branch);
            test.tick(&recovered);
            test.tick();
            test.tick();
            auto wrapped = request(vmul, 64, 12);
            Redirect wrap{61, false};
            test.tick(&wrapped);
            test.tick(nullptr, &wrap);
            auto self = request(vdot4_acc, 65, 13);
            Redirect flush_self{65, true};
            test.tick(&self);
            test.tick(nullptr, &flush_self);
            test.tick();
            test.tick();
            if (test.accepted != 13 || test.killed != 3 || test.written != 10)
                throw std::runtime_error("incomplete directed scenarios");
            std::printf("EXU_REDIRECT_PASS accepted=%u killed_in_flight=%u written=%u latency=2\n",
                        test.accepted, test.killed, test.written);
        }
        Test stress(argv[2]);
        stress.probe_unsupported_stall();
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
