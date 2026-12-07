# Flight spike 3: damage attribution. Reads dmg_take, dmg_save and dmg_inflictor on the player edict
# in SV_WriteDamageToMessage (just before sv_main.c clears them), resolves the inflictor and the
# inflictor's .owner, and prints one DMG line per hit. The player has 9999 health and no god mode;
# each enemy is put down alone in the arena (a crawler phase runs in drgbox).
# Run: tests/run-headless.sh tests/flight_spike_damage.gdb ; DRG_ARGS="+terrain_festive 0" for stock
# dressing, nothing for the festive default, DRG_ARGS="-game tcj" for that mod. Read DMG lines in
# $TMPDIR/drg-headless.log.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 200
continue
break SV_WriteDamageToMessage if ent->v.dmg_take != 0 || ent->v.dmg_save != 0
commands 2
silent
printf "DMG %s take=%g save=%g infl=%s model=%s | owner=%s model=%s | crawler(infl)=%d crawler(owner)=%d saucer(owner)=%d hp=%g\n", $phase, ent->v.dmg_take, ent->v.dmg_save, (char*)PR_GetString(((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.classname), (char*)PR_GetString(((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.model), (char*)PR_GetString(((edict_t*)((char*)sv.qcvm.edicts + ((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.owner))->v.classname), (char*)PR_GetString(((edict_t*)((char*)sv.qcvm.edicts + ((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.owner))->v.model), (int)SV_Terrain_IsCrawler(((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))), (int)SV_Terrain_IsCrawler(((edict_t*)((char*)sv.qcvm.edicts + ((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.owner))), (int)SV_Enemies_IsSaucer(((edict_t*)((char*)sv.qcvm.edicts + ((edict_t*)((char*)sv.qcvm.edicts + ent->v.dmg_inflictor))->v.owner))), ent->v.health
continue
end
set $phase = "setup"
call (void)Cbuf_AddText("terrain_crawlers 0; terrain_worm 0; terrain_saucers 0; terrain_yetis 0; terrain_santabots 0; terrain_ruins 0; map drgarena\n")
condition 1 cls.signon == 4
ignore 1 30
continue
condition 1
set $phase = "grunt"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy monster_army 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE grunt done\n")
ignore 1 3
continue
set $phase = "ogre"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy monster_ogre 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE ogre done\n")
ignore 1 3
continue
set $phase = "knight"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy monster_knight 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE knight done\n")
ignore 1 3
continue
set $phase = "enforcer"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy monster_enforcer 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE enforcer done\n")
ignore 1 3
continue
set $phase = "saucer"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy saucer 0 0 100 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE saucer done\n")
ignore 1 3
continue
set $phase = "yeti"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy yeti 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE yeti done\n")
ignore 1 3
continue
set $phase = "robot0"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy robot0 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE robot0 done\n")
ignore 1 3
continue
set $phase = "robot1"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy robot1 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE robot1 done\n")
ignore 1 3
continue
set $phase = "robot2"
call (void)Cbuf_AddText("terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_spawnenemy robot2 0 0 40 270; terrain_wake\n")
ignore 1 700
continue
call (void)Cbuf_AddText("echo PHASE robot2 done\n")
ignore 1 3
continue
set $phase = "crawler"
call (void)Cbuf_AddText("terrain_crawlers 3; map drgbox\n")
condition 1 cls.signon == 4
ignore 1 30
continue
condition 1
set var svs.clients[0].edict->v.health = 9999
set var svs.clients[0].edict->v.armorvalue = 100
set var svs.clients[0].edict->v.armortype = 0.6
call (void)Cbuf_AddText("terrain_wake\n")
ignore 1 1500
continue
call (void)Cbuf_AddText("terrain_ents; condump; quit\n")
ignore 1 10
continue
