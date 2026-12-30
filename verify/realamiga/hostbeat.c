/*
 * hostbeat -- keep FS-UAE's host-directory drives from losing a reply.
 *
 * Started in the background by call-on-ustartup for every emulator run.
 * Sends the AmiLisp: drive one ACTION_IS_FILESYSTEM packet every 2 seconds
 * and does nothing else: no memory, no output, no file is touched.
 *
 * Why: FS-UAE serves a host-directory drive from a thread of its own.  That
 * thread counts a finished packet (cmds_sent++) and then raises
 * uae_int_requested; the CPU thread clears the flag and looks for units with
 * new packets (filesys.cpp, filesys_iteration / exter_int_helper, 3.2.35).
 * Nothing orders those accesses or makes them atomic, so now and then the
 * flag is cleared and the packet not seen: the program that sent it sleeps in
 * Write() (Wait on SIGB_DOS) until ANY later packet to a host drive raises
 * the flag again.  Measured on an arm64 Mac: about one reply in a million
 * lost on the 68040 config, one in 60000 on the 68020 one.  In the test
 * suite, which writes its log with one packet per string, that was a stop of
 * 240 s -- until the wedge diagnostic opened its log file on the same drive
 * -- or a run killed by the watchdog.
 *
 * With the beat a lost reply costs 2 seconds at most.  A real Amiga does not
 * have the problem and never runs this.
 */
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>

#define BEAT_TICKS (2 * TICKS_PER_SECOND)

int main(void)
{
    struct MsgPort *drive = DeviceProc((STRPTR)"AmiLisp:");

    if (!drive)
        return RETURN_FAIL;
    while (!(SetSignal(0, 0) & SIGBREAKF_CTRL_C)) {
        Delay(BEAT_TICKS);
        DoPkt(drive, ACTION_IS_FILESYSTEM, 0, 0, 0, 0, 0);
    }
    return RETURN_OK;
}
