import("stdfaust.lib");
declare name "Arp";
declare options "[midi:on]";
// Hold a chord: its notes play one after the other, in time with the song.
// A MIDI effect makes no sound itself. It reads keys from [midi:key N] and plays notes with [midi:keyon N].

rate   = nentry("Rate[style:menu{'1/4':4;'1/8':2;'1/16':1}]", 1, 1, 4, 1);
length = hslider("Length", 0.5, 0.1, 0.9, 0.01);
level  = hslider("Velocity", 0.8, 0.01, 1, 0.01);

// the song: running or not, and its position in sixteenths (it only moves on in patches that have a clock control)
playing  = checkbox("h:song/play[midi:start][midi:stop]");
clock    = checkbox("h:song/clock[midi:clock]");
position = attach(hslider("h:song/position[midi:songpos]", 0, 0, 1e9, 0.0001), clock) / rate + 0.001;
step     = floor(position);
newStep  = step != step';
gate     = playing * (ma.frac(position) < length);

KEYS = 128;
held(k) = checkbox("v:keys/key %k[midi:key %k][hidden:1]") > 0;
// the lowest held key above key c, 999 for none
above(c) = par(k, KEYS, ba.if(held(k) & (k > c), k, 999)) : ba.parallelMin(KEYS);
// at each step the next held key, after the highest the lowest again
chosen = pick ~ _
with {
  pick(last) = ba.if(newStep, ba.if(above(last) < 999, above(last), above(-1)), last);
};
force = level : ba.sAndH(newStep);

note(k) = (chosen == k) * gate * force : hbargraph("v:notes/note %k[midi:keyon %k][hidden:1]", 0, 1);
process = attach(0, par(k, KEYS, note(k)) :> _);
