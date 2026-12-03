#pragma once

#include <cstdint>
#include "mp_jump_pure.h"

namespace game::coop::jump {

// Initializes jump tracking state
void Init();

// Poll-thread input, after PvP/menu/life blocking. Physics consumes it once.
void CaptureInput(bool jump_pressed,bool crouch_held,bool allowed);

// Called once per frame on the engine thread to handle jump inputs,
// kinematic updates, mid-air crouching and landing detection.
void Frame(float dt);

struct MotionView { float x=0,y=0,z=0,vertical_speed=0; bool airborne=false; };
MotionView MotionSnapshot();

// Returns true if the local player is currently in mid-air.
bool IsAirborne();

// Returns true if the local player is airborne and still ascending (velocity_y > 0).
// Used by the ground detection hook to avoid prematurely canceling the jump impulse.
bool IsAirborneUpward();

// Returns true if the local player is airborne and actively crouching mid-air (duck jump).
bool IsCrouching();

// Current vertical velocity in m/s.
float CurrentVelocityY();

// Current ballistic spread angle in radians (CS:GO style).
float CurrentSpreadAngle();

// Applies ballistic jump spread to an input normalized direction vector.
void ApplyShotSpread(const float in_dir[3], float out_dir[3]);

// Resets jump state upon player spawn or death.
void Reset();

} // namespace game::coop::jump
