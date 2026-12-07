# Walks every cell of the built-in `first` flight headless, to check each cell loads, spawns its
# roster and runs: it lets each fight run ~4 s, probes the space around the player, ends it with
# flight_skip, votes "same" and tags "none". Not a fight test: read the cell_start records
# (roster, load_s) and the `flight_probe` lines in condump. Run: tests/run-headless.sh tests/flight_first.gdb
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("gl_cshiftpercent 0; flight_seed 7; flight_demos 0; flight first\n")
set $f = 0
set $seen = 0
commands 1
silent
if sv_flight_phase != 0
  set $seen = 1
end
if sv_flight_phase == 4
  set $f = $f + 1
  if $f == 20
    call (void)Cbuf_AddText("flight_probe\n")
  end
  if $f == 240
    call (void)Cbuf_AddText("flight_skip\n")
  end
else
  if sv_flight_phase == 6
    set $f = $f + 1
    if $f == 30
      call (void)Cbuf_AddText("flight_vote same\n")
    end
  else
    if sv_flight_phase == 7
      set $f = $f + 1
      if $f == 30
        call (void)Cbuf_AddText("flight_tag none\n")
      end
    else
      set $f = 0
      if $seen == 1 && sv_flight_phase == 0
        call (void)Cbuf_AddText("condump; quit\n")
        set $seen = 2
      end
    end
  end
end
continue
end
continue
