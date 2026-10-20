#pragma once
#include <stdint.h>
typedef struct { uint64_t sum; uint32_t count,max,over15,over30; } timing_samples_t;
typedef struct { timing_samples_t gaps; int64_t last; uint32_t reports,pauses; } timing_stream_t;
static inline void timing_sample(timing_samples_t *s,uint32_t us)
{ s->sum+=us;++s->count;if(us>s->max)s->max=us;s->over15+=us>15000;s->over30+=us>30000; }
static inline void timing_arrival(timing_stream_t *s,int64_t now)
{
    if(s->reports && now>=s->last) {
        uint64_t gap=now-s->last;
        if(gap<=100000) timing_sample(&s->gaps,(uint32_t)gap);
        else ++s->pauses; // Idle and stalls cannot be distinguished from timing alone.
    }
    ++s->reports;s->last=now;
}
