# The grapple is not a weapon, and the wheel never lands on the lava sprayer. Run:
#   tests/run-headless.sh tests/workshop_grapple.gdb
# Output (in run/id1/condump.txt) lines to read:
#   GR_HEALTH0 / GR_HEALTH_DEFAULT: the shambler's health before and after 4 s of held fire with the grapple at
#     its default workshop_grapple_damage 0 (must be equal), GR_THROWS_DEFAULT the throws counted (breakpoint 2
#     on the hook leaving the player: held fire on a monster re-throws at most every workshop_grapple_rethrow 0.5 s).
#   GR_HEALTH_DAMAGE: after workshop_grapple_damage 10 and a fresh 4 s of held fire the health must be lower.
#   GR_LAVA_OFF: impulse 72 leaves the tool as it was (no lavagun), and workshop_lava reads 0.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
# shp "<tag>" prints the spawned shambler (found by movetype step) and the player; shh prints the hook state (debug aid)
define shp
  set $i = 1
  set $m = 0
  while $i < sv.qcvm.num_edicts
    set $e = (edict_t *)((char *)sv.qcvm.edicts + $i * sv.qcvm.edict_size)
    if $e->free == 0 && $e->v.movetype == 4 && $e->v.takedamage != 0
      set $m = $e
    end
    set $i = $i + 1
  end
  set $pl = (edict_t *)((char *)sv.qcvm.edicts + sv.qcvm.edict_size)
  if $m != 0
    printf "GR_SHAMBLER %s health %d player %.0f %.0f %.0f yaw %.0f\n", $arg0, (int)$m->v.health, $pl->v.origin[0], $pl->v.origin[1], $pl->v.origin[2], $pl->v.v_angle[1]
  else
    printf "GR_SHAMBLER %s not found\n", $arg0
  end
end
define shh
  printf "GR_HOOK state %d anchor %.0f %.0f %.0f pitch %.1f\n", ws_players[1].hook_state, ws_players[1].anchor[0], ws_players[1].anchor[1], ws_players[1].anchor[2], ((edict_t *)((char *)sv.qcvm.edicts + sv.qcvm.edict_size))->v.v_angle[0]
end
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("terrain_crawlers 0; map drgarena\n")
ignore 1 40
continue
call (void)Cbuf_AddText("god; notarget; terrain_clearmonsters all; impulse 71\n")
ignore 1 100
continue
call (void)Cbuf_AddText("terrain_spawnenemy monster_shambler 300\n")
ignore 1 60
continue
break sv_workshop.c:514
ignore 2 1000000
call (void)Cbuf_AddText("echo GR_START; workshop_info; workshop_lava\n")
ignore 1 10
continue
call (void)Cbuf_AddText("echo GR_DEFAULT\n")
ignore 1 10
continue
shp "GR_DEFAULT"
printf "GR_TIME GR_DEFAULT start %f\n", sv.qcvm.time
call (void)Cbuf_AddText("+attack\n")
ignore 1 40
continue
shh
ignore 1 260
continue
call (void)Cbuf_AddText("-attack\n")
printf "GR_TIME GR_DEFAULT end %f\n", sv.qcvm.time
ignore 1 30
continue
call (void)Cbuf_AddText("echo GR_DEFAULT_AFTER\n")
ignore 1 10
continue
shp "GR_DEFAULT_AFTER"
info breakpoints
call (void)Cbuf_AddText("workshop_grapple_damage 10; echo GR_DAMAGE10\n")
ignore 1 10
continue
shp "GR_DAMAGE10"
printf "GR_TIME GR_DAMAGE10 start %f\n", sv.qcvm.time
call (void)Cbuf_AddText("+attack\n")
ignore 1 40
continue
shh
ignore 1 260
continue
call (void)Cbuf_AddText("-attack\n")
printf "GR_TIME GR_DAMAGE10 end %f\n", sv.qcvm.time
ignore 1 30
continue
call (void)Cbuf_AddText("echo GR_DAMAGE10_AFTER\n")
ignore 1 10
continue
shp "GR_DAMAGE10_AFTER"
info breakpoints
call (void)Cbuf_AddText("workshop_grapple_damage 0; workshop_grapple_rethrow 0; echo GR_NORETHROW\n")
ignore 1 10
continue
shp "GR_NORETHROW"
printf "GR_TIME GR_NORETHROW start %f\n", sv.qcvm.time
call (void)Cbuf_AddText("+attack\n")
ignore 1 40
continue
shh
ignore 1 260
continue
call (void)Cbuf_AddText("-attack\n")
printf "GR_TIME GR_NORETHROW end %f\n", sv.qcvm.time
ignore 1 30
continue
call (void)Cbuf_AddText("echo GR_NORETHROW_AFTER\n")
ignore 1 10
continue
shp "GR_NORETHROW_AFTER"
info breakpoints
call (void)Cbuf_AddText("echo GR_LAVA_OFF; impulse 70\n")
ignore 1 20
continue
call (void)Cbuf_AddText("workshop_info; impulse 72\n")
ignore 1 20
continue
call (void)Cbuf_AddText("workshop_info; workshop_tool lavagun\n")
ignore 1 20
continue
call (void)Cbuf_AddText("workshop_info; workshop_lava\n")
ignore 1 10
continue
call (void)Cbuf_AddText("condump\n")
ignore 1 5
continue
call (void)Cbuf_AddText("quit\n")
ignore 1 5
continue
