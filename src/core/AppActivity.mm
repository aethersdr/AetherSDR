#include "AppActivity.h"
#include "LogManager.h"

#import <Foundation/Foundation.h>

namespace AetherSDR {

void keepAppActive()
{
    static id<NSObject> activity = nil;   // held for the life of the process
    if (activity) {
        return;
    }
    // No App Nap, but idle system sleep is still allowed: sleep is governed
    // only by "Prevent system sleep while connected" (SleepInhibitor).
    activity = [[[NSProcessInfo processInfo]
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                          reason:@"AetherSDR audio, DAX and TCI streaming"] retain];
    if (activity) {
        qCInfo(lcAudio) << "AppActivity: App Nap disabled (idle sleep still allowed)";
    } else {
        qCWarning(lcAudio) << "AppActivity: beginActivityWithOptions returned nil";
    }
}

void* beginLatencyCriticalActivity()
{
    // LatencyCritical only: the App Nap and sleep bits stay with
    // keepAppActive() and SleepInhibitor.
    id<NSObject> activity = [[NSProcessInfo processInfo]
        beginActivityWithOptions:NSActivityLatencyCritical
                          reason:@"AetherSDR connected to a radio"];
    if (!activity) {
        qCWarning(lcAudio) << "AppActivity: LatencyCritical beginActivityWithOptions returned nil";
        return nullptr;
    }
    qCInfo(lcAudio) << "AppActivity: LatencyCritical held while connected";
    return (void*)[activity retain];
}

void endLatencyCriticalActivity(void* token)
{
    id<NSObject> activity = (id<NSObject>)token;
    [[NSProcessInfo processInfo] endActivity:activity];
    [activity release];
    qCInfo(lcAudio) << "AppActivity: LatencyCritical released";
}

} // namespace AetherSDR
