# Casts a flight vote by aiming and firing. Run: tests/run-headless.sh tests/flight_vote_target.gdb
# Drives the built-in `smoke` flight (two pairs, 8 second caps). In pair 1's vote it turns the view toward
# target 2 ("2 SECOND") with flight_debug_lookat and holds +attack; pair 2's vote is cast with
# `flight_vote same`. A screenshot of the vote is taken beside condump.txt.
# Then: python3 -I tests/flight_check.py <the new file in run/id1/flight> --via target,cmd
# Expect "raw":"2" with "via":"target" for the first vote.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("gl_cshiftpercent 0; flight_seed 5; flight smoke\n")
condition 1 sv_flight_phase == 4 && sv_flight_cell == 0
ignore 1 20
continue
call (void)Cbuf_AddText("flight_debug_hurtme 10; flight_mark good; flight_status\n")
ignore 1 40
continue
call (void)Cbuf_AddText("flight_debug_kill; echo VOTE killed one\n")
condition 1 sv_flight_phase == 6 && sv_flight_cell == 1
ignore 1 3
continue
condition 1
printf "VOTE open: phase=%d style=%s\n", sv_flight_phase, Cvar_FindVar("flight_vote_style")->string
call (void)Cbuf_AddText("flight_debug_lookat 2\n")
ignore 1 3
continue
call (void)Cbuf_AddText("flight_status\n")
ignore 1 40
continue
call (void)Cbuf_AddText("screenshot png\n")
ignore 1 5
continue
call (void)Cbuf_AddText("+attack\n")
condition 1 sv_flight_phase == 7 && sv_flight_cell == 1
ignore 1 2
continue
call (void)Cbuf_AddText("-attack\n")
printf "VOTE after shot: phase=%d\n", sv_flight_phase
call (void)Cbuf_AddText("flight_tag great\n")
condition 1 sv_flight_phase == 6 && sv_flight_cell == 3
ignore 1 100
continue
call (void)Cbuf_AddText("flight_vote same\n")
condition 1 sv_flight_phase == 0 && sv_flight_cell == 3
ignore 1 20
continue
call (void)Cbuf_AddText("condump; quit\n")
condition 1
ignore 1 10
continue
