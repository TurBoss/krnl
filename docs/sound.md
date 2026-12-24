# Sound

`snd-srv` drives the sound cards and serves `/dev/snd`:

| File | Use |
|---|---|
| `pcmC<N>D0p` | samples to play on card N; every open is a stream of its own |
| `pcmC<N>D0c` | samples recorded by card N ([hda-capture.md](hda-capture.md)) |
| `controlC<N>` | state of the card; commands `vol 0..100`, `mute 0/1`, `toggle`, `louder`, `quieter`, `beep` |
| `seq` | simple tones: `note HZ MS` |
| `opl3` | an FM synthesizer for each open |

The interface is in `include/abi/audio.h`, a client for C++ in `user/common/pcm_stream.h`.

## Streams

A stream has 48 kHz 16-bit stereo samples until its program writes a `PcmParams` at the file offset `kPcmParams`: 8 to 32
bits, any number of channels up to `kPcmMaxChannels` and any rate from `kPcmMinRate` to `kPcmMaxRate`. After that it can
`write` samples, which waits while the ring of the stream is full, or read a `PcmInfo` at that offset and map the ring to
put the samples there by itself.

The server gives a stream the first of these that is possible:

1. A free hardware stream that reads the ring of the program by DMA. Nobody copies the samples, and with the mapped ring
   the program itself has put them there. Cards with several hardware streams, as VirtIO sound, play as many programs
   this way, and the hardware or the host mixes them.
2. The mixer. The server plays a ring of its own on one hardware stream and adds all streams to it that have none. This
   happens when all hardware streams are taken: the program that has the last one joins the mixer. It also happens when
   the card cannot play the format of the stream or has no volume control and the volume is not 100.

The mixer sums 24-bit samples, resamples linearly, and runs at 44.1 kHz or more. It works in steps of 10 ms and stays
40 ms ahead. A card returns to playing directly when its next stream starts after the mixer has ended.

`cat /dev/snd/controlC0` shows it: `streams=` hardware streams of the card, `open=` streams of programs, `direct=` and
`mixed=` how many of them play each way, `underruns=` how often samples came too late.

## Drivers

A driver in `snd/drivers` has `streams` hardware streams with `play_open`, `play_run` and `play_position` when the
hardware reads a ring by itself: HDA, AC'97 and VirtIO. The others have one `write_pcm`, which the server feeds from the
same rings.

## FM synthesis

A program writes registers to `/dev/snd/opl3`, either as `OplWrite` records with the time of each, or as text:
`reg BANK REGISTER VALUE`, `note CHANNEL HZ 0/1`, `reset`. The first program has the real chip if the machine has an OPL3.
All others, and all programs on other machines, have an emulated OPL3 each (`snd/snd-srv/opl3.cc`), which is mixed into
card 0. Without a card, a real OPL2 is used, too.

## Tests

`tests/host/snd-test/build.sh` tests conversion, mixing and the synthesizer on the host. `scripts/test-snd.py` plays
several programs at a time on HDA, AC'97, USB, Sound Blaster 16 and VirtIO cards of QEMU and measures their tones in what
the card has played.
