# Flight spike 2: wall time from the `map` command to the player being spawned (client signon 4
# and the server's client slot spawned), in the same process, so every load after the first is warm.
# Run: tests/run-headless.sh tests/flight_spike_load.gdb ; read the LOADTIME lines gdb prints
# (they land in $TMPDIR/drg-headless.log). The cave's own population is off, as in a flight cell.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 200
continue
call (void)Cbuf_AddText("terrain_crawlers 0; terrain_worm 0; terrain_saucers 0; terrain_yetis 0; terrain_santabots 0; terrain_ruins 0\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_karst 0\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgarena\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME arena run1: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("terrain_karst 0\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgbox\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME box_cave run1: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("terrain_karst 7\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgbox\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME box_karst7 run1: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("terrain_karst 0\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgarena\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME arena run2: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("terrain_karst 0\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgbox\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME box_cave run2: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("terrain_karst 7\n")
ignore 1 3
continue
set $t0 = (double)Sys_DoubleTime()
call (void)Cbuf_AddText("map drgbox\n")
condition 1 cls.signon == 4 && svs.clients[0].spawned
continue
set $t1 = (double)Sys_DoubleTime()
condition 1
printf "LOADTIME box_karst7 run2: %.3f s\n", $t1 - $t0
ignore 1 60
continue
call (void)Cbuf_AddText("quit\n")
ignore 1 5
continue
