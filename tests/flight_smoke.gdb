# Drives the built-in `smoke` flight (two pairs, 8 s caps) headless and leaves its JSONL in
# <basedir>/id1/flight/. Run: tests/run-headless.sh tests/flight_smoke.gdb
# Then: python3 -I tests/flight_check.py <that file>
# What it does, by phase (sv_flight_phase: 4 fight, 6 vote, 7 tag; sv_flight_cell is 0-based):
#   cell 0 fight: damages the player (flight_debug_hurtme), marks a moment (flight_mark good), kills
#                 the nearest monster (flight_debug_kill)
#   pair 1 vote:  flight_vote 1, then a tag by flight_tag great
#   pair 2 vote:  the number key, as `impulse 2` (read on the server and consumed before the progs)
#   pair 2 tag:   left alone, so the 10 s timeout records "none"
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
printf "SMOKE before: terrain_crawlers=%s terrain_seed=%s\n", Cvar_FindVar("terrain_crawlers")->string, Cvar_FindVar("terrain_seed")->string
call (void)Cbuf_AddText("gl_cshiftpercent 0; flight_seed 5; flight smoke\n")
condition 1 sv_flight_phase == 4 && sv_flight_cell == 0
ignore 1 20
continue
call (void)Cbuf_AddText("flight_debug_hurtme 10; flight_mark good; flight_status\n")
ignore 1 40
continue
call (void)Cbuf_AddText("flight_debug_kill; echo SMOKE killed one\n")
condition 1 sv_flight_phase == 6 && sv_flight_cell == 1
ignore 1 20
continue
call (void)Cbuf_AddText("flight_vote 1\n")
condition 1 sv_flight_phase == 7 && sv_flight_cell == 1
ignore 1 20
continue
call (void)Cbuf_AddText("flight_tag great\n")
condition 1 sv_flight_phase == 6 && sv_flight_cell == 3
ignore 1 20
continue
call (void)Cbuf_AddText("impulse 2\n")
condition 1 sv_flight_phase == 0 && sv_flight_cell == 3
ignore 1 20
continue
printf "SMOKE restored: terrain_crawlers=%s terrain_seed=%s terrain_crawler_pounce=%s\n", Cvar_FindVar("terrain_crawlers")->string, Cvar_FindVar("terrain_seed")->string, Cvar_FindVar("terrain_crawler_pounce")->string
call (void)Cbuf_AddText("flight_status; condump\n")
condition 1
ignore 1 10
continue
call (void)Cbuf_AddText("quit\n")
ignore 1 5
continue
