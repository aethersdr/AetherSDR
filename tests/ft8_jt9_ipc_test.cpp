// FT8/FT4 tool: the control words jt9 is driven by (Ft8Jt9Ipc.h), 3.0's and 3.2's, against what jt9 itself reads and
// writes there (3.0.2 lib/jt9a.f90; 3.2.0-rc1 lib/decoder_ipc_control.cpp). No jt9 is run.
#include "models/Ft8Jt9Ipc.h"

#include <cstdio>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", what);
    if (!ok) ++failures;
}
} // namespace

int main()
{
    // jt9com.f90's sizes: 3 or 4 integers, then ss, savg, sred, id2 and the settings.
    const Ft8Jt9Ipc v30(Ft8Jt9Ipc::Form::Wsjtx30), v32(Ft8Jt9Ipc::Form::Wsjtx32);
    check(v30.headerBytes() == 12 && v32.headerBytes() == 16, "header: 12 bytes in 3.0, 16 in 3.2");
    check(offsetof(dec_data_t, ss) == 0 && offsetof(dec_data_t, d2) == sizeof(float) * (184 * 6827 + 6827 + 5760),
          "payload: starts with ss, and the audio follows ss, savg and sred");
    check(v30.needsLock() && !v32.needsLock(), "the lock: used by 3.0 only");

    std::vector<int> memory(size_t(v32.totalBytes()) / sizeof(int) + 1, -1);
    int* w = memory.data();
    {
        Ft8Jt9Ipc ipc(Ft8Jt9Ipc::Form::Wsjtx30);
        ipc.initialize(w);
        check(w[0] == 0 && w[1] == 0 && w[2] == 0 && static_cast<void*>(ipc.payload(w)) == w + 3, "3.0: starts idle, payload after 3 words");
        check(ipc.requestDecode(w, 41) && w[0] == 41 && w[1] == 1, "3.0: a request is the stage and start = 1");
        w[1] = 0;   // jt9 took it
        check(ipc.isFinished("<DecodeFinished>   0  12        0") && !ipc.isFinished("120000  -5  0.1 1500 ~  CQ K1ABC FN42"),
              "3.0: its end line has no generation");
        check(ipc.acknowledge(w, 41) && w[1] == 0 && w[2] == 1, "3.0: acknowledged with done = 1");
        Ft8Jt9Ipc::quit(w);
        check(w[1] == 999, "3.0: quit is start = 999");
    }
    {
        Ft8Jt9Ipc ipc(Ft8Jt9Ipc::Form::Wsjtx32);
        w[3] = 77;
        ipc.initialize(w);
        check(w[0] == 0 && w[1] == 0 && w[2] == 2 && w[3] == 0 && static_cast<void*>(ipc.payload(w)) == w + 4,
              "3.2: starts idle with protocol version 2, payload after 4 words");
        w[3] = 5;
        check(ipc.requestDecode(w, 41) && w[0] == 1 && w[1] == 1 && w[2] == 2 && w[3] == 0,
              "3.2: a request is a new generation, no progress, state ready");
        check(!ipc.requestDecode(w, 47) && w[0] == 1, "3.2: no second request while one is pending");
        w[1] = 2;   // jt9 decodes
        check(!ipc.requestDecode(w, 47) && !ipc.acknowledge(w, 41) && w[1] == 2, "3.2: nothing changes while it decodes");
        w[1] = 3;   // jt9 is done
        check(Ft8Jt9Ipc::isStatusLine("<DecodeStarted> gen=1") && !ipc.isFinished("<DecodeStarted> gen=1"), "3.2: its start line is not a decode, nor an end");
        check(ipc.isFinished("<DecodeFinished>   0  12        0 gen=1"), "3.2: the end of this generation");
        check(!ipc.isFinished("<DecodeFinished>   0  12        0 gen=11") && !ipc.isFinished("<DecodeFinished>   0  12        0"),
              "3.2: another generation's end, or none, is not ours");
        check(ipc.acknowledge(w, 41) && w[1] == 0, "3.2: acknowledged: idle again");
        check(ipc.requestDecode(w, 47) && w[0] == 2, "3.2: the next request has the next generation");
        Ft8Jt9Ipc::quit(w);
        check(w[1] == 999 && w[2] == 2, "3.2: quit is state 999; the version stays, so jt9 reads it");
        check(!ipc.requestDecode(w, 50) && !ipc.acknowledge(w, 50) && w[1] == 999, "3.2: nothing undoes a quit");
    }
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
