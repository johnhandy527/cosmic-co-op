#pragma once

namespace g2c {

// Asks the OS to treat this process as foreground work for its whole life: no efficiency-mode
// throttling and no move to efficiency cores when the window is unfocused, minimized or absent.
void hostPerfInit();

// Called at the start of the emulated console's busy threads (the game's CPU, the GX command and worker
// threads). On Apple platforms it gives the thread the user-interactive quality of service, which the
// scheduler keeps on the performance cores: a std::thread starts at the default class, which iOS may
// run on the efficiency cores, at a fraction of the speed. Elsewhere it does nothing.
void hostPerfGameThread();

}  // namespace g2c
