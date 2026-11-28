#pragma once
#include "PostProcessing.h"
class FXAA :
    public PostProcessing
{

public:
	FXAA();
	void CreateResources(ID3D11Device* device);
	// input is the tonemapped image with luma in alpha
	// otherView: a second view drawn in the same frame (the prefab editor's), it always goes to the post processing target
	void Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, ID3D11ShaderResourceView* input, bool otherView = false);
};

