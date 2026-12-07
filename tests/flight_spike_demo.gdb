# Flight spike 1: does a demo recorded on a terrain map replay the terrain, digs included?
# Run: tests/run-headless.sh tests/flight_spike_demo.gdb
# Records `spikedemo` on drgbox, digs twice, notes the client's terrain hash and a screenshot, stops,
# then plays the demo back and reads the client's hash again once the playback clock has passed the dig.
# Expect: the playback-early line shows the live-before hash and op count, the playback line the live-end ones; the two "terrain_clhash" client values equal (playback replays the stuffed terrain ops).
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 200
continue
call (void)Cbuf_AddText("terrain_crawlers 0; terrain_worm 0; terrain_saucers 0; terrain_yetis 0; terrain_santabots 0; record spikedemo drgbox\n")
condition 1 cls.signon == 4
ignore 1 200
continue
condition 1
call (void)Cbuf_AddText("god; notarget; crosshair 0; echo PHASE live-before; terrain_clhash; screenshot\n")
ignore 1 30
continue
set $tpre = (double)sv.qcvm.time
call (void)Cbuf_AddText("setpos 0 0 0 0 0 0\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_dig 90; echo PHASE live-dig1; terrain_clhash\n")
ignore 1 40
continue
set $tdig = (double)sv.qcvm.time
print $tdig
call (void)Cbuf_AddText("terrain_dig 70; terrain_clhash; screenshot; echo PHASE live-dig2\n")
ignore 1 40
continue
call (void)Cbuf_AddText("terrain_clhash; screenshot; echo PHASE live-final\n")
ignore 1 400
continue
call (void)Cbuf_AddText("terrain_clhash; screenshot; echo PHASE live-end\n")
ignore 1 10
continue
set $tend = (double)sv.qcvm.time
call (void)Cbuf_AddText("stop; playdemo spikedemo\n")
ignore 1 3
continue
condition 1 cls.demoplayback && cl.mtime[0] > $tpre
continue
call (void)Cbuf_AddText("echo PHASE playback-early; terrain_clhash\n")
ignore 1 3
continue
condition 1 cls.demoplayback && cl.mtime[0] > $tend - 0.5
continue
condition 1
call (void)Cbuf_AddText("echo PHASE playback; terrain_clhash; screenshot\n")
ignore 1 30
continue
call (void)Cbuf_AddText("terrain_clhash; condump; quit\n")
ignore 1 5
continue
