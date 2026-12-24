// values.h: PushFlow's values that cross as named items (PmMethod.report): the fields of pushflow::Status and ::Telemetry by their own
// names, one list for the part that writes them and the forwarder that reads them.
#pragma once
#define PM_PUSHFLOW_NUMBERS(V) \
    V(warmupMs) V(selfCheckDb) V(splitCheckDb) V(wholeMs) V(splitMs) V(padW) V(padH) V(staticShapes) V(queued) V(poolHeld) \
    V(grids) V(alignCorners) V(maskForFirst)
#define PM_PUSHFLOW_TEXTS(V) \
    V(provider) V(model) V(precision) V(splitState) V(guardState) V(predictState)
#define PM_PUSHFLOW_TELEMETRY(V) \
    V(inferences) V(fullPacks) V(timePacks) V(encoderRuns) V(featureHits) V(featureMisses) V(guardFrames) V(guardMended) \
    V(guardHeld) V(guardTiles) V(predictFrames) V(predictCounted) V(predictMoving) V(predictHeld) V(motionPairs) V(motionX) \
    V(motionY) V(alignedApart) V(alignedApartNow) V(inferP50Ms) V(inferP95Ms) V(inferMaxMs)
