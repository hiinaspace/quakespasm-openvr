# Before/after stills of one cave view for the terrain shading and flare changes (2026-12-12):
#   DRG_ARGS="+terrain_karst 7 +terrain_karst_features 255 +terrain_seed 1 +terrain_director 0" \
#     tests/run-headless.sh tests/terrain_look.gdb <basedir>
# (add "+terrain_look_spot N" to DRG_ARGS for another of terrain_look_find's spots)
# Same seed, camera and settings; only the look cvars change between shots. The screenshots are numbered in this order
# (condump.txt lists them as "Wrote ..."):
#   before (the old look: 12 hard light steps, flat normals, (1 - d/r)^2 falloff, lamp 450 at 0.85, flare 1.0)
#   shading (retro light steps and smooth normals, the old lamp and falloff)
#   after (everything new: also DarkPlaces falloff, lamp 300 at 0.5, flare 1.2)
#   then a flare dropped 300 units ahead: flare_before, flare_after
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
call (void)Cbuf_AddText("terrain_look_find\n")
ignore 1 60
continue
call (void)Cbuf_AddText("r_terrain_lightsteps 1; r_terrain_smooth 0; r_terrain_dlight_falloff 0; r_terrain_lamp 450; r_terrain_lamp_strength 0.85; r_terrain_flare_strength 1\n")
ignore 1 120
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 6
continue
call (void)Cbuf_AddText("r_terrain_lightsteps 2; r_terrain_smooth 1; r_terrain_dlight_falloff 0; r_terrain_lamp 450; r_terrain_lamp_strength 0.85; r_terrain_flare_strength 1\n")
ignore 1 120
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 6
continue
call (void)Cbuf_AddText("r_terrain_lightsteps 2; r_terrain_smooth 1; r_terrain_dlight_falloff 1; r_terrain_lamp 300; r_terrain_lamp_strength 0.5; r_terrain_flare_strength 1.2\n")
ignore 1 120
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 6
continue
call (void)Cbuf_AddText("terrain_flare_ahead 300\n")
ignore 1 100
continue
call (void)Cbuf_AddText("r_terrain_lightsteps 1; r_terrain_smooth 0; r_terrain_dlight_falloff 0; r_terrain_lamp 450; r_terrain_lamp_strength 0.85; r_terrain_flare_strength 1\n")
ignore 1 40
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 6
continue
call (void)Cbuf_AddText("r_terrain_lightsteps 2; r_terrain_smooth 1; r_terrain_dlight_falloff 1; r_terrain_lamp 300; r_terrain_lamp_strength 0.5; r_terrain_flare_strength 1.2\n")
ignore 1 40
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 6
continue
call (void)Cbuf_AddText("echo LOOK DONE; condump; quit\n")
ignore 1 20
continue
