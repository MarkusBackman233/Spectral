#pragma once
#include "pch.h"
#include "Matrix.h"

// Eye adaptation for the tonemapper. Exposures are in stops (EV), the final multiplier is 2^EV
struct AutoExposureSettings
{
	bool Enabled = true;
	float CompensationEV = 0.0f;	// added to the metered exposure, + is brighter
	float MinEV = 1.0f;			// limits of the metered exposure, a black screen stops at MaxEV
	float MaxEV = 5.0f;
	float BrightAdaptSpeed = 0.8f;	// per second, when the view gets brighter (eyes adapt to light fast)
	float DarkAdaptSpeed = 0.6f;	// per second, when the view gets darker
};

class Camera
{
public:
	Camera() {};

	// Set from the game's camera component while playing (GameStateManager)
	AutoExposureSettings AutoExposure;

	Math::Matrix& GetWorldMatrix();
	const Math::Matrix& GetProjectionMatrix() const;
	const Math::Matrix& GetViewMatrix() const;
	const Math::Matrix& GetViewProjectionMatrix() const;

	virtual void CreateViewAndPerspective() = 0;

protected:

	Math::Matrix m_matrix;
	Math::Matrix m_viewMatrix;
	Math::Matrix m_projectionMatrix;
	Math::Matrix m_viewProjectionMatrix;
};

