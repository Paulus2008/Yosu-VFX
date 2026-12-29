#pragma once

// Value layout of the nodes that bend a picture (catalog: Library/WarpEffects.cpp,
// Library/PlanarEffects.cpp).

// transform.lensdistort
namespace LensValues {
inline constexpr int Mode = 0; // 0 undistort, 1 redistort, 2 STMap
inline constexpr int K1 = 1;
inline constexpr int K2 = 2;
inline constexpr int K3 = 3;
inline constexpr int P1 = 4;
inline constexpr int P2 = 5;
inline constexpr int CenterX = 6;
inline constexpr int CenterY = 7;
inline constexpr int Squeeze = 8;
inline constexpr int Overscan = 9;
inline constexpr int Filter = 10;
inline constexpr int Map = 11; // of an STMap: 0 undistort, 1 redistort
} // namespace LensValues

// transform.gridwarp
namespace GridValues {
inline constexpr int Columns = 0;
inline constexpr int Rows = 1;
inline constexpr int Amount = 2;
inline constexpr int Mix = 3;
inline constexpr int Filter = 4;
inline constexpr int Outside = 5;
} // namespace GridValues

// transform.cornerpin
namespace CornerPinValues {
inline constexpr int To = 0;   // eight values (Corners)
inline constexpr int From = 8; // eight values
inline constexpr int Follow = 16; // of a wired tracker: 0 its corners, 1 To moves with it
inline constexpr int Filter = 17;
inline constexpr int Invert = 18;
inline constexpr int MotionBlur = 19;
inline constexpr int Samples = 20;
inline constexpr int Shutter = 21; // degrees
inline constexpr int Count = 22;
} // namespace CornerPinValues
