# The VR off hand's grapple, server path (no headset). Run: tests/run-headless.sh tests/workshop_offhand.gdb
# The commands a VR client sends (workshop_offhand, workshop_offhook with the hand's pose) are issued by
# hand. Expected lines, in order:
#   PHASE start     tool none, offhand 0 hook 0
#   PHASE held      offhand 1 hook 0 (grapple drawn from the off-hand holster; tool still none)
#   PHASE thrown    offhand 1 hook 2 (the hook anchored on the ceiling above the start)
#   PHASE firing    shells lower than at PHASE held (+attack fired the shotgun) while the player is pulled up:
#                   terrain_probe z well above PHASE start; tool still none
#   PHASE tool      impulse 71 (grapple as the weapon-hand tool) is refused while the off hand has it: tool none
#   PHASE released  offhand 0 hook 0
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("terrain_crawlers 0; map drgbox\n")
ignore 1 40
continue
call (void)Cbuf_AddText("god; notarget\n")
ignore 1 360
continue
call (void)Cbuf_AddText("impulse 9; impulse 2\n")
ignore 1 40
continue
call (void)Cbuf_AddText("echo PHASE start; workshop_info; terrain_probe\n")
ignore 1 10
continue
call (void)Cbuf_AddText("cmd workshop_offhand 1\n")
ignore 1 20
continue
call (void)Cbuf_AddText("echo PHASE held; workshop_info\n")
ignore 1 10
continue
call (void)Cbuf_AddText("cmd workshop_offhook 1 0 0 0 0 0 1\n")
ignore 1 60
continue
call (void)Cbuf_AddText("echo PHASE thrown; workshop_info\n")
ignore 1 10
continue
call (void)Cbuf_AddText("+attack\n")
ignore 1 100
continue
call (void)Cbuf_AddText("-attack; echo PHASE firing; workshop_info; terrain_probe\n")
ignore 1 10
continue
call (void)Cbuf_AddText("impulse 71\n")
ignore 1 20
continue
call (void)Cbuf_AddText("echo PHASE tool; workshop_info\n")
ignore 1 10
continue
call (void)Cbuf_AddText("cmd workshop_offhook 0; cmd workshop_offhand 0\n")
ignore 1 30
continue
call (void)Cbuf_AddText("echo PHASE released; workshop_info; condump\n")
ignore 1 20
continue
call (void)Cbuf_AddText("quit\n")
continue
