# Checks the two Single Player menu rows that exist only during a flight: "End this fight" (the
# cursor starts there) and "Stop the flight". Run: tests/run-headless.sh tests/flight_menu.gdb
# Expect in the JSONL: cell 1 ends with reason "skip", cell 2 with "stopped", no vote records.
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
call (void)M_Menu_SinglePlayer_f()
printf "MENU cursor=%d flightrow=%d items=%d\n", m_singleplayer_cursor, 3 + !!m_singleplayer_showlevels + !!m_singleplayer_showkarst, 3 + !!m_singleplayer_showlevels + !!m_singleplayer_showkarst + (sv_flight_phase ? 2 : 0)
ignore 1 5
continue
call (void)M_Keydown(13, 0)
printf "MENU after end-fight: key_dest=%d m_state=%d\n", key_dest, m_state
condition 1 sv_flight_phase == 4 && sv_flight_cell == 1
ignore 1 20
continue
printf "MENU reached second fight\n"
call (void)M_Menu_SinglePlayer_f()
call (void)M_Keydown((int)K_DOWNARROW, 0)
ignore 1 5
continue
call (void)M_Keydown(13, 0)
condition 1 sv_flight_phase == 0
ignore 1 20
continue
printf "MENU flight stopped: phase=%d\n", sv_flight_phase
call (void)M_Menu_SinglePlayer_f()
printf "MENU idle items cursor=%d\n", m_singleplayer_cursor
call (void)Cbuf_AddText("quit\n")
condition 1
ignore 1 5
continue
