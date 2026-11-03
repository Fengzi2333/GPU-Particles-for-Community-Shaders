// The runner copies the exact standalone production contract from IBL.h, unchanged.
#include "l3a_availability_contract.h"
#include <cstdio>
// State transitions use the exact source lifetime publisher and IBL consumer contract.
int main()
{
    unsigned cases=0,failed=0;
    for(unsigned bits=0;bits<32;bits++) {
        // Only loaded + view + completed capture + both shaders can qualify.
        bool expected=bits==27; // 1 | 2 | 8 | 16; capturePending (4) must be clear.
        bool actual=IBLDiffuseAvailability::HasEnvironmentSource(bits&1,bits&2,bits&4,bits&8,bits&16);
        failed+=actual!=expected;cases++;
    }
    // Exhaustive current/stale epoch, mode/scene drift, enable and individual source states.
    for(unsigned producedMode=0;producedMode<4;producedMode++)
    for(unsigned currentMode=0;currentMode<4;currentMode++)
    for(unsigned bits=0;bits<1024;bits++) {
        bool valid=bits&1, sameFrame=bits&2, producedInterior=bits&4, currentInterior=bits&8;
        bool enabled=bits&16, envProduced=bits&32, skyProduced=bits&64;
        bool envAvailable=bits&128, skyAvailable=bits&256, sceneAllowed=bits&512;
        IBLDiffuseAvailability state{42,producedMode,producedInterior,valid,envProduced,skyProduced};
        // Independent truth table: no implementation helper is used to compute the expectation.
        bool expected=false;
        if(valid && sameFrame && producedMode==currentMode && producedInterior==currentInterior && enabled && sceneAllowed) {
            if(currentMode==0 || currentMode==1)
                expected=envProduced && envAvailable && (currentInterior || (skyProduced && skyAvailable));
            else
                expected=currentInterior || (skyProduced && skyAvailable);
        }
        bool actual=state.IsReady(sameFrame?42:43,currentMode,currentInterior,enabled&&sceneAllowed,envAvailable,skyAvailable);
        failed += actual!=expected;cases++;
    }
    unsigned transitionCases=0,transitionFailed=0;
    auto expect=[&](const char* name,bool actual,bool expected) {
        transitionCases++; transitionFailed+=actual!=expected;
        if(actual!=expected) std::printf("TRANSITION FAILED: %s got=%u expected=%u\n",name,unsigned(actual),unsigned(expected));
    };
    IBLDiffuseAvailability epoch{42,0,false,true,true,true};
    DynamicCubemapSourceEpoch source;
    source.Invalidate();
    source.MarkInitialized();
    unsigned& generation=source.generation;
    epoch.environmentGeneration=generation;
    auto consume=[&](unsigned mode=0,bool enabled=true,bool env=true,bool sky=true) {
        return epoch.IsReady(42,mode,false,enabled,env && source.initialized,sky,generation);
    };
    expect("projected current env",consume(),true);
    // Real failing order: IBL projects -> time reset -> capture clears resetCapture
    // in the same update -> inference/copy -> particle consumes old SH, with all
    // ordinary availability markers restored. Generation is the only distinction.
    source.Invalidate();
    expect("reset pending",consume(0,true,false),false);
    source.MarkInitialized();
    expect("reset then recapture restores markers but not SH epoch",consume(),false);
    epoch.environmentGeneration=generation;
    expect("fresh projection after recapture",consume(),true);
    source.MarkInitialized();
    expect("ordinary capture does not invalidate projection",consume(),true);
    expect("effective mode changes to DALC",consume(3),false);
    epoch.mode=3; epoch.environmentProduced=false;
    expect("new effective DALC projection needs sky only",consume(3,true,false),true);
    source.Invalidate();
    expect("env reset does not invalidate DALC-only mode",consume(3,true,false),true);
    expect("effective mode changes back to env",consume(0),false);
    epoch.mode=0;
    expect("env mode has no projection since DALC mode",consume(),false);
    source.MarkInitialized();
    epoch.environmentProduced=true;epoch.environmentGeneration=generation;
    expect("env projection restored",consume(),true);
    expect("disabled after projection",consume(0,false),false);
    epoch.valid=false;
    expect("cache clear invalidates epoch",consume(),false);
    epoch.valid=true;source.Invalidate();source.MarkInitialized();
    expect("source rebuild with restored views rejects old epoch",consume(),false);
    epoch.environmentGeneration=generation;
    expect("fresh projection after source rebuild",consume(),true);
    std::printf("L3A_TRANSITION_CASES=%u L3A_TRANSITION_FAILED=%u\n",transitionCases,transitionFailed);
    failed+=transitionFailed;
    std::printf("L3A_AVAILABILITY_CASES=%u L3A_AVAILABILITY_FAILED=%u\n",cases,failed);
    return failed?1:0;
}
