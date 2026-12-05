#ifndef RS_WEATHER_DEPTH_USH
#define RS_WEATHER_DEPTH_USH
// One horizontal depth sample per metre, on an immutable 256 m world tile.
// Keep the padded-map helpers available to authored legacy Niagara/material graphs.
float2 RS_WeatherDepthUV(float2 D,float InvWidth) { return 0.5f+float2(D.y,-D.x)*InvWidth; }
bool RS_WeatherMapped(float2 UV) { return all(UV>=0.0f) && all(UV<1.0f); }
float2 RS_WeatherPlaneUV(float2 UV,float Plane) { return float2(UV.x,(UV.y+Plane)*0.5f); }
#define RS_TILE_SIDE 256
#define RS_TEXEL_CM 100.0f
#define RS_TILE_CM (RS_TILE_SIDE * RS_TEXEL_CM)
#define RS_SLOT_MARKER 8000000.0f
// The fast producer writes world X along image columns and world Y along rows.
// A cell wraps only after the signed range check, otherwise an old roof could
// repeat every 128 metres and erase all precipitation in the distance.
bool RS_RollingRoofPixel(float2 CellOffset, int2 CentreWrap, int Side, out int2 Pixel)
{
    int2 D = (int2)floor(CellOffset);
    Pixel = (CentreWrap + D) & (Side - 1);
    return all(D >= -Side / 2) && all(D < Side / 2);
}
int RS_PosMod3(int A) { int R=A%3; return R<0 ? R+3 : R; }
int2 RS_SlotOrigin(int Slot,int Columns) { return int2(Slot%Columns,Slot/Columns)*RS_TILE_SIDE; }
int2 RS_ChunkTexel(float2 Fraction)
{
    int2 XY=clamp((int2)floor(Fraction*RS_TILE_SIDE),0,RS_TILE_SIDE-1);
    // Capture looks down. Image columns increase along world +Y, rows along -X.
    return int2(XY.y,RS_TILE_SIDE-1-XY.x);
}
float RS_Lookup(Texture2D Roof,int I,int Width,int Row)
{ return Roof.Load(int3(I%Width,Row+I/Width,0)).r; }
#endif
