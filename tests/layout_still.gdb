# One eye-level still of a crew room (docs/missions.md, "Layout"), headless on the GPU:
#   DRG_MAP=drgbig DRG_ARGS='+terrain_karst 7 +terrain_karst_room 1 +terrain_seed 8 +mission_next holdout
#     +terrain_director 0 +alias layout_pos "setpos X Y Z PITCH YAW 0"' tests/run-headless.sh tests/layout_still.gdb <basedir>
# The camera is the layout_pos alias (world coordinates from the server's "Karst layout" and drill lines).
# The screenshot lands beside <basedir>/id1/condump.txt.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 400
continue
call (void)Cbuf_AddText("god; notarget; terrain_clearmonsters all; viewsize 120; r_drawviewmodel 0; crosshair 0; scr_showfps 0; con_notifytime 0\n")
ignore 1 30
continue
call (void)Cbuf_AddText("layout_pos\n")
ignore 1 120
continue
call (void)Cbuf_AddText("screenshot png\n")
ignore 1 6
continue
call (void)Cbuf_AddText("echo LAYOUT STILL DONE; condump; quit\n")
ignore 1 20
continue
