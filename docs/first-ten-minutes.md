# Your first ten minutes

A walkthrough for a new operator with nothing but a laptop and two
recordings. By the end you will have processed a programme, heard it before
and after, and watched (and heard) the processor switch to backup audio
when the programme went silent, then come back.

## What you need

- AirProc installed and running: see [Getting started](getting-started.md).
  The page is at http://127.0.0.1:8740/.
- Two recordings, MP3, WAV or FLAC. A few minutes of music or speech each.
  Call them `programme.mp3` and `backup.mp3`. Pick two that sound clearly
  different, so you can tell which one is playing.
- Headphones.

The programme needs a silent gap in it, longer than the 10 seconds the
processor waits before it decides an input has gone. Add 20 seconds of
silence to the end of it, so every time it loops it goes quiet:

    ffmpeg -i programme.mp3 -af apad=pad_dur=20 programme-with-gap.mp3

(Or in Audacity: click at the end, *Generate > Silence*, 20 seconds, then
export.) Make a folder, for example `Backup audio` in your home folder, and
put `backup.mp3` in it.

## 1. Loop the programme (2 minutes)

1. Open the **Overview** page and press **Change set-up**.
2. Press **+ Add input**, choose **Audio file, looped**, press **Upload a
   file from this computer** and pick `programme-with-gap.mp3`. Press **Add
   input**.
3. Press **Backup folder and network** and type the full path of your
   `Backup audio` folder (for example `/Users/you/Backup audio` or
   `C:\Users\you\Backup audio`).
4. Press **Apply changes**. After a second the input shows **On air** and
   the Backup folder shows **Ready**, with `backup.mp3` as next up.

If the Backup folder shows **Cannot play**, the line under it says why:
usually no audio files in the folder or a file that will not open.

## 2. Process it for streaming (3 minutes)

1. On the Overview, make sure the **Streaming** chain is switched on.
2. Choose **Stream out** beside the **Listen** button at the top of the
   page, then press **Listen**. You are hearing the processed streaming
   output.
3. Press and hold **Hold to compare**. While you hold it you hear the same
   programme unprocessed; let go and the processing is back. Do it a few
   times on a loud passage and a quiet one. The processed sound should be
   more even in level.
4. Open the **Streaming** page. The meters at the top show loudness and how
   hard each stage is working. Try a preset from the **Presets** page and
   compare again.

## 3. Lose the programme (5 minutes)

Keep listening to **Stream out** and go back to the **Overview**.

1. Wait for the end of the programme recording. The input level drops and
   its badge counts **Quiet 1 s, 2 s, ...**
2. At 10 seconds the badge says **Silent**, the switch moves to the Backup
   folder, and you hear `backup.mp3` fade in. The Backup folder shows **On
   air** and *playing backup.mp3*.
3. The programme loops back to the start. Once it has had audio for 5
   seconds it goes back on air and the backup fades out.
4. Open the **Events** page. You will find *On air: Backup folder*, the
   warning that the backup folder was on air, and *On air:* your programme
   when it came back, each with the time.

That is a successful failover. The three times (silence level, how long
before switching, how long before coming back) are under **Silence
switching** at the foot of the Overview, and explained in [Inputs and
outputs](inputs-and-outputs.md#inputs-and-the-silence-switch-over).

## Try a failure that matters

Move `backup.mp3` out of the folder and let the programme go silent again.
The Backup folder goes on air, finds nothing to play, and after two seconds
shows **On air, no audio**. Events records a fault: *the backup folder is on
air but cannot play: listeners hear silence*. Put the file back and the
audio returns within a couple of seconds, the fault clears, and Events
notes that too.

On a real station this is the alert to send to the engineer's phone: see
[Access and security](access-and-security.md) for webhooks.

## Next

- Run it next to your real stream for a week before putting it on air:
  take a feed of your programme, send AirProc's output to a second Icecast
  mount, and listen to both. When something sounds wrong or the page says
  something surprising, save a short recording and note the time, then
  look in Events.
- [Processing](processing.md) explains every stage, so you know what you are
  changing.
