// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "PrecipitationField.h"
#include "Misc/AutomationTest.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWeatherPrecipitationTest,"ShaderLibrary.Weather.PrecipitationAndBindings",
    EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)

bool FWeatherPrecipitationTest::RunTest(const FString&)
{
    using namespace WeatherField;
    WeatherField::FField Field;
    for (bool Snow : {false,true})
    {
        int32 Count=0, Distant=0;
        bool CorrectSpeed=true;
        Field.Visit(-24601.,15003.,304.,17.,16000.,1500.,1.f,Snow,[&](const FDrop& P)
        {
            ++Count;
            Distant+=P.X*P.X+P.Y*P.Y>12000.*12000.;
            CorrectSpeed &= Snow ? -P.VZ>=45. && -P.VZ<=110. : -P.VZ>=850. && -P.VZ<=1800.;
        });
        TestTrue(TEXT("Field visible on the first frame"),Count>0);
        TestTrue(TEXT("Drops reach beyond 120 metres"),Distant>100);
        TestTrue(TEXT("Preset fall speed"),CorrectSpeed);
    }
    TestTrue(TEXT("Faster rain produces a longer streak"),StreakLength(2.,1600.)>StreakLength(2.,900.));
    TestTrue(TEXT("Translucent rain"),SpriteAlpha(false,0.,0.)>0.f && SpriteAlpha(false,0.,0.)<.6f);
    TestEqual(TEXT("Round snow coverage"),SpriteAlpha(true,.6,.2),SpriteAlpha(true,.2,.6));
    TestEqual(TEXT("Transparent sprite corners"),SpriteAlpha(true,.95,.95),0.f);
    int Index=0;
    TestTrue(TEXT("Negative edge of rolling grid"),RoofIndex(-95,-64,-31,0,Index));
    TestFalse(TEXT("Outside grid is open sky"),RoofIndex(33,0,-31,0,Index));
    auto* Decal=LoadObject<UMaterialInterface>(nullptr,TEXT("/ShaderLibrary/Decals/M_WeatherDecal.M_WeatherDecal"));
    TestTrue(TEXT("Bundled deferred decal"),Decal && Decal->GetMaterial() && Decal->GetMaterial()->MaterialDomain==MD_DeferredDecal);
    auto* Sprites=LoadObject<UMaterialInterface>(nullptr,TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
    TestTrue(TEXT("Cooked translucent sprite material"),Sprites && Sprites->GetBlendMode()==BLEND_Translucent);
    return true;
}
#endif
