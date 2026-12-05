# Script event runtime smoke tests

Validated on 2026-11-02 on codex/script-events, Windows, GL33,
using the existing retail Remastered data directory.

## Single player

Run scripts/Start.ps1 with -GameDir pointing to the game data, --render gl33,
--simulate pointing to script_events.eden, --duration 15, --no-strict, and
-LogFile pointing to a fresh log. Wrap launches with scripts/with-game-lock.sh.
Require SCRIPT_EVENTS_PASS in the log; process exit alone is insufficient.

This exercises SQS registration/emission, scheduled SQF via execVM, all four
single-player scopes, and removal. The expected accumulator is 15.

## Dedicated server and one client

Build PoseidonServer and PoseidonGame. Run the server using scripts/Start.ps1
-App Server -GameDir <data> --simulate <script_events_mp.eden> --duration 40
--mp-auto-start 1 --port 21985 --private --no-strict -LogFile <server-log>.
Run the client using scripts/Start.ps1 -GameDir <data> --render gl33
--connect 127.0.0.1 --port 21986 --connect-port 21985 --mp-assign WEST:1
--name EventTest --no-strict -LogFile <client-log>.
Hold the game lock around the complete pair; bound both process lifetimes.
Require SCRIPT_EVENTS_MP_PASS in a fresh server log.

Observed after the resolver fix: client-to-server request carrying player,
server object-targeted reply carrying the same player, client equality check
against its own player, and acknowledgement all passed over loopback. Both
client and server logs contain EVT_* markers. Automated tests also passed:
3,593 assertions in 294 cases ([scriptEvents],[evaluator],[network]).

Root cause of the earlier null object: ResolveServerNetworkObject called
NetworkServer::GetObject, an unimplemented stub. It now resolves through
NetworkManager's local simulation object registry. The before-fix trace showed
a valid object ID encoded on the client but unresolved on the server; after the
fix the same transmitted ID resolves on both sides.

textLog now writes to ordinary client logs as well as simulation logs. Set
POSEIDON_TRACE_SCRIPT_OBJECTS=1 before launch for encode/decode object-ID traces;
leave the environment variable unset for normal operation.

## Dedicated server and two clients

The separate [two-client fixture](script_events_two_clients.eden/README.md)
passed on 2026-11-02 against engine `c8cfb038b`. Both clients reported
global=1, targeted=1, wrongRecipient=0; the server reported global=1 and received
reports from two distinct player objects. Use isolated cache, temporary, profile,
and machine-ID settings for each process, as documented with that fixture.

## Remaining validation and environment notes

These tests do not prove exactly-once delivery under network faults, hosted-server
behavior, ownership transfer, group targeting, save/load behavior, mission restart,
late join, or permission-denial behavior.
The WGPU/DX12 launch crashed during render-pipeline creation before the mission;
GL33 ran successfully. No renderer fix was made.
Default-content generation required installing the missing Python scipy package.
