/*
 * AUDIONT - playback through a ring the back-end feeds itself
 *
 * The PC speaker, the LPT DACs and the Gravis UltraSound do not read the engine's
 * 48 kHz ring by DMA: the back-end takes the frames out of it at the device rate
 * (from its timer DPC) and hands them to the device (a ring the PIT interrupt plays,
 * GUS memory).  The engine is clocked by what the device has played.
 *
 * 8-bit and PWM devices use an area-averaging (box) decimator, which costs a few
 * operations per input frame; the GUS (16-bit) uses the windowed sinc resampler.
 */
#include "audiont.h"

void SwInit(SWOUT *s, ULONG rate, ULONG channels, BOOLEAN sinc)
{
    SwFree(s);
    memset(s, 0, sizeof(*s));
    s->Rate = rate;
    s->Channels = channels;
    s->Sinc = sinc;
    s->Step = (ULONG)(((ULONGLONG)ENG_RATE << 16) / rate);
    if (sinc) RsInit(&s->Rs, ENG_RATE, rate);
}

void SwFree(SWOUT *s)
{
    if (s->Sinc) RsFree(&s->Rs);
    s->Sinc = FALSE;
}

void SwReset(SWOUT *s)
{
    s->Pulled = s->DevWritten = s->DevPlayed = 0;
    s->Phase = 0; s->AccL = s->AccR = 0; s->Starved = 0;
    if (s->Sinc) RsReset(&s->Rs);
}

/* frames device frames (stereo LONG pairs, 16-bit range) from the play ring */
ULONG SwPull(CARD *c, SWOUT *s, LONG *out, ULONG frames)
{
    const SHORT *ring = c->PlayRing.Va;
    ULONG f, w = s->Step >> 4;            /* weights in 1/4096 input frame */
    if (s->Sinc) {
        RsFromRing(&s->Rs, ring, RING_FRAMES, &s->Pulled, c->WrittenFrames, out, frames, &s->Starved);
        s->DevWritten += frames;
        return frames;
    }
    for (f = 0; f < frames; f++) {
        ULONG need = s->Step;
        LONG al = 0, ar = 0;
        while (need) {
            ULONG take = 65536 - s->Phase, wt;
            LONG l = 0, r = 0;
            if (take > need) take = need;
            if (s->Pulled < c->WrittenFrames) {
                const SHORT *p = ring + (ULONG)(s->Pulled % RING_FRAMES) * 2;
                l = p[0]; r = p[1];
            } else if (!s->Phase) s->Starved++;
            wt = take >> 4;
            al += l * (LONG)wt;
            ar += r * (LONG)wt;
            s->Phase += take;
            need -= take;
            if (s->Phase >= 65536) { s->Phase = 0; s->Pulled++; }
        }
        out[f * 2] = al / (LONG)w;
        out[f * 2 + 1] = ar / (LONG)w;
    }
    s->DevWritten += frames;
    return frames;
}

/* engine frames that have been heard: those pulled, less what still waits in the device */
ULONGLONG SwPlayCount(SWOUT *s)
{
    ULONGLONG q = s->DevWritten > s->DevPlayed ? s->DevWritten - s->DevPlayed : 0;
    ULONGLONG e = q * ENG_RATE / s->Rate;
    return s->Pulled > e ? s->Pulled - e : 0;
}

ULONG SwWant(SWOUT *s, ULONG leadMs)
{
    ULONGLONG q = s->DevWritten > s->DevPlayed ? s->DevWritten - s->DevPlayed : 0;
    ULONG target = s->Rate * leadMs / 1000;
    return q >= target ? 0 : (ULONG)(target - q);
}
