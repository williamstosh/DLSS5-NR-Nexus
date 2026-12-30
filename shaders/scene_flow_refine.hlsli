// MFG Unlock 2.1.1, Copyright (c) 2026 ImDreamt, MIT.
// Based on MFG Unlocker, Copyright (c) 2026 Michael Robles, MIT.
// Original fine search and symmetric subpixel refinement from compose.hlsl.
// The same on the luma: the block's FLOW_BLOCK x FLOW_BLOCK luma texels at the middles of its coarse texels, against
// the frame before moved by `shift` luma texels and the jitter's own step. MFG Unlock 2.1.1: without the step a
// block's best place was a whole texel to one side of it, everywhere the same side, and a camera that stood still was
// measured as moving by up to half a pixel (0.67 px a place in the test scene): DLSS blurred the picture on that.
float FineCost(int2 origin, int2 shift)
{
    const int pitch = int(flow.z);
    const int2 first = origin * pitch + pitch / 2 + shift;
    const int2 last = first + (FLOW_BLOCK - 1) * pitch;
    if (first.x < 0 || first.y < 0 || last.x >= int(sources.z) || last.y >= int(sources.w))
        return -1.0;
    const float2 jitter = JitterStep();
    float cost = 0.0;
    [loop] for (int y = 0; y < FLOW_BLOCK; ++y)
    {
        [loop] for (int x = 0; x < FLOW_BLOCK; ++x)
        {
            const int2 texel = origin * pitch + pitch / 2 + int2(x, y) * pitch;
            cost += abs(lumaNow.Load(int3(texel, 0)) - LumaBeforeAt(texel + shift, jitter));
        }
    }
    return cost;
}

// Where between whole texels the cost is least, from the least cost and its two neighbours: the costs are sums of
// absolute differences, which fall and rise in straight lines to either side of the true place. Nothing where the
// least cost is next to nothing beside them (a match that is exact as it stands).
float Between(float before, float least, float after)
{
    const float larger = max(before, after);
    if (!(larger > least) || least < 0.05 * min(before, after))
        return 0.0;
    return clamp(0.5 * (before - after) / (larger - least), -0.5, 0.5);
}

// MFG Unlock 2.1.1: the block's place to a few hundredths of a texel. The costs above compare a picture read
// between its texels with one read on them, on a half-size luma whose finest detail folds over: on real pictures of one
// scene moved by known parts of a pixel they were 0.17 px off at a typical place, and 0.1 px all one way over a frame,
// enough for DLSS to smear a fine texture. Here both pictures are smoothed alike and read half of the part of a texel
// each, and the difference is solved along the picture's own slopes (Lucas and Kanade): 0.03 px and 0.02 px there.
#define REFINE_STEPS 2
#define REFINE_TAPS 5
#define REFINE_SURE (1.0 / 255.0)
static const float REFINE_WEIGHT[REFINE_TAPS] = {0.0988, 0.2399, 0.3226, 0.2399, 0.0988};
static const float REFINE_SLOPE[REFINE_TAPS] = {-0.1555, -0.1889, 0.0, 0.1889, 0.1555};

// The smoothed luma at `at` (luma texels, a texel's middle at a half) and its slopes: x the value, y and z per texel.
float3 SmoothedNow(float2 at)
{
    float3 sum = 0.0;
    [loop] for (int y = 0; y < REFINE_TAPS; ++y)
    {
        [loop] for (int x = 0; x < REFINE_TAPS; ++x)
            sum += lumaNow.SampleLevel(linearClamp, (at + float2(x - 2, y - 2)) / float2(sources.zw), 0.0)
                * float3(REFINE_WEIGHT[x] * REFINE_WEIGHT[y], REFINE_SLOPE[x] * REFINE_WEIGHT[y], REFINE_WEIGHT[x] * REFINE_SLOPE[y]);
    }
    return sum;
}
float3 SmoothedBefore(float2 at)
{
    float3 sum = 0.0;
    [loop] for (int y = 0; y < REFINE_TAPS; ++y)
    {
        [loop] for (int x = 0; x < REFINE_TAPS; ++x)
            sum += lumaBefore.SampleLevel(linearClamp, (at + float2(x - 2, y - 2)) / float2(sources.zw), 0.0)
                * float3(REFINE_WEIGHT[x] * REFINE_WEIGHT[y], REFINE_SLOPE[x] * REFINE_WEIGHT[y], REFINE_WEIGHT[x] * REFINE_SLOPE[y]);
    }
    return sum;
}

// `start`, the whole way in luma texels from the block at `origin` to its place in the picture before (the jitter's
// step in it), refined. `start` itself where the block is no better matched after it, or it runs off.
float2 Refined(int2 origin, float2 start)
{
    const int pitch = int(flow.z);
    const float2 whole = round(start);
    float2 way = start;
    float first = 0.0;
    [loop] for (int turn = 0; turn <= REFINE_STEPS; ++turn)
    {
        const float2 half_ = (way - whole) * 0.5;
        float miss = 0.0, xx = 0.0, xy = 0.0, yy = 0.0;
        float2 pull = float2(0.0, 0.0);
        [loop] for (int y = 0; y < FLOW_BLOCK; ++y)
        {
            [loop] for (int x = 0; x < FLOW_BLOCK; ++x)
            {
                const float2 at = float2(origin * pitch + pitch / 2 + int2(x, y) * pitch) + 0.5;
                const float3 now = SmoothedNow(at - half_), before = SmoothedBefore(at + whole + half_);
                const float apart = now.x - before.x;
                const float2 slope = (now.yz + before.yz) * 0.5;
                // What does not move with the most of the block (another surface in it) weighs little.
                const float weight = 1.0 / (abs(apart) + REFINE_SURE);
                miss += abs(apart);
                xx += weight * slope.x * slope.x;
                xy += weight * slope.x * slope.y;
                yy += weight * slope.y * slope.y;
                pull += weight * slope * apart;
            }
        }
        if (turn == 0)
            first = miss;
        if (turn == REFINE_STEPS)
            return miss < first && all(abs(way - start) < 1.0) ? way : start;
        // An edge tells its place across itself alone: along it the small part added on both ways holds the answer.
        const float hold = 1e-3 * (xx + yy) + 1e-9;
        xx += hold;
        yy += hold;
        way += clamp(float2(yy * pull.x - xy * pull.y, xx * pull.y - xy * pull.x) / (xx * yy - xy * xy), -0.5, 0.5);
    }
    return start;
}
