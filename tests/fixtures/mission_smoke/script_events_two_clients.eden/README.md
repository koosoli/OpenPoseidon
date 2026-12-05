# Two-client named-event smoke test

Use engine commit c8cfb038b or later on codex/script-events. Start a dedicated
server and two GL33 clients, using scripts/Start.ps1. Hold scripts/with-game-lock.sh
around the complete session. Use separate POSEIDON_TEST_MACHINE_ID,
POSEIDON_CACHE_DIR, POSEIDON_TEMP_DIR, and POSEIDON_USER_DIR values for each
process; otherwise the clients contend for the downloaded __cur_mp.pbo.

Server: --simulate <this folder> --duration 120 --mp-auto-start 2 --port 21985
--private --no-strict. Client 1: --render gl33 --connect 127.0.0.1 --port 21986
--connect-port 21985 --mp-assign WEST:1 --name EventClient1 --no-strict.
Client 2: same, but --port 21987 --mp-assign WEST:2 --name EventClient2.
Give each process its own -LogFile. Bound the session and terminate only its
processes afterwards. Initial GL33 frames with fresh profiles can take tens of
seconds; 40 seconds proved insufficient for startup on the test machine.

Both clients register handlers before reporting ready. The server waits for both
ready reports, broadcasts once, and targets each player separately. Each client
observes a ten-second window and reports global count, target count, and wrong
recipient count. The server also checks its own global count and requires reports
from two distinct player objects. Require SCRIPT_EVENTS_TWO_CLIENTS_PASS in the
server log and EVT_CLIENT_RESULT with global=1 targeted=1 wrongRecipient=0 in
both client logs. Process exit alone is not a pass.

This is a loopback smoke test, not a guarantee of exactly-once behavior under
packet loss/reconnects, nor coverage of hosted servers or ownership transfer.

Validated 2026-11-02 against c8cfb038b: both clients reported global=1,
targeted=1, wrongRecipient=0; the server reported global=1 and
SCRIPT_EVENTS_TWO_CLIENTS_PASS. The isolated profiles used 1000 m preferred
view distance and low graphics settings; fresh defaults used 50 km and delayed
startup substantially. Only test profiles were changed.
