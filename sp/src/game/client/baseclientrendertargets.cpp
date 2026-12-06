//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Implementation for CBaseClientRenderTargets class.
//			Provides Init functions for common render textures used by the engine.
//			Mod makers can inherit from this class, and call the Create functions for
//			only the render textures the want for their mod.
//=============================================================================//

#include "cbase.h"
#include "baseclientrendertargets.h"						// header	
#include "materialsystem/imaterialsystemhardwareconfig.h"	// Hardware config checks
#include "materialsystem/imaterial.h"
#include "materialsystem/imaterialvar.h"
#include "materialsystem/itexture.h"
#include "tier0/icommandline.h"
#ifdef EZ2_VR
#include "vr_manager.h"
#include "tier1/KeyValues.h"
#endif

#ifdef EZ2_VR
CBaseClientRenderTargets g_EZ2ClientRenderTargets;
EXPOSE_SINGLE_INTERFACE_GLOBALVAR(
	CBaseClientRenderTargets, IClientRenderTargets,
	CLIENTRENDERTARGETS_INTERFACE_VERSION, g_EZ2ClientRenderTargets );
#endif

ITexture* CBaseClientRenderTargets::CreateWaterReflectionTexture( IMaterialSystem* pMaterialSystem, int iSize )
{
	return pMaterialSystem->CreateNamedRenderTargetTextureEx2(
		"_rt_WaterReflection",
		iSize, iSize, RT_SIZE_PICMIP,
		pMaterialSystem->GetBackBufferFormat(), 
		MATERIAL_RT_DEPTH_SHARED, 
		TEXTUREFLAGS_CLAMPS | TEXTUREFLAGS_CLAMPT,
		CREATERENDERTARGETFLAGS_HDR );
}

ITexture* CBaseClientRenderTargets::CreateWaterRefractionTexture( IMaterialSystem* pMaterialSystem, int iSize )
{
	return pMaterialSystem->CreateNamedRenderTargetTextureEx2(
		"_rt_WaterRefraction",
		iSize, iSize, RT_SIZE_PICMIP,
		// This is different than reflection because it has to have alpha for fog factor.
		IMAGE_FORMAT_RGBA8888, 
		MATERIAL_RT_DEPTH_SHARED, 
		TEXTUREFLAGS_CLAMPS | TEXTUREFLAGS_CLAMPT,
		CREATERENDERTARGETFLAGS_HDR );
}

ITexture* CBaseClientRenderTargets::CreateCameraTexture( IMaterialSystem* pMaterialSystem, int iSize )
{
	return pMaterialSystem->CreateNamedRenderTargetTextureEx2(
		"_rt_Camera",
		iSize, iSize, RT_SIZE_DEFAULT,
		pMaterialSystem->GetBackBufferFormat(),
		MATERIAL_RT_DEPTH_SHARED, 
		0,
		CREATERENDERTARGETFLAGS_HDR );
}

//-----------------------------------------------------------------------------
// Purpose: Called by the engine in material system init and shutdown.
//			Clients should override this in their inherited version, but the base
//			is to init all standard render targets for use.
// Input  : pMaterialSystem - the engine's material system (our singleton is not yet inited at the time this is called)
//			pHardwareConfig - the user hardware config, useful for conditional render target setup
//-----------------------------------------------------------------------------
void CBaseClientRenderTargets::InitClientRenderTargets( IMaterialSystem* pMaterialSystem, IMaterialSystemHardwareConfig* pHardwareConfig )
{
	// Water effects
	m_WaterReflectionTexture.Init( CreateWaterReflectionTexture( pMaterialSystem ) );
	m_WaterRefractionTexture.Init( CreateWaterRefractionTexture( pMaterialSystem ) );

	// Monitors
	m_CameraTexture.Init( CreateCameraTexture( pMaterialSystem ) );

#ifdef EZ2_VR
	uint32 width = 0;
	uint32 height = 0;
	m_EZ2VRMirrorMaterial.Shutdown();
	if ( g_EZ2VRManager.GetEyeRenderTargetSize( width, height ) )
	{
		const int textureFlags = TEXTUREFLAGS_RENDERTARGET
			| TEXTUREFLAGS_CLAMPS | TEXTUREFLAGS_CLAMPT;
		pMaterialSystem->BeginRenderTargetAllocation();
		ITexture* left = pMaterialSystem->CreateNamedRenderTargetTextureEx2(
			"_rt_EZ2VR_Left", width, height, RT_SIZE_NO_CHANGE, IMAGE_FORMAT_RGBA8888,
			MATERIAL_RT_DEPTH_SEPARATE, textureFlags, 0 );
		ITexture* right = pMaterialSystem->CreateNamedRenderTargetTextureEx2(
			"_rt_EZ2VR_Right", width, height, RT_SIZE_NO_CHANGE, IMAGE_FORMAT_RGBA8888,
			MATERIAL_RT_DEPTH_SEPARATE, textureFlags, 0 );
		pMaterialSystem->EndRenderTargetAllocation();

		if ( left && right && !left->IsError() && !right->IsError() )
		{
			m_EZ2VREyeTextures[0].Init( left );
			m_EZ2VREyeTextures[1].Init( right );
		}
		else
		{
			Warning( "[EZ2VR] Client render-target initialization failed for eye targets (%ux%u).\n",
				width, height );
		}
	}
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Shut down each CTextureReference we created in InitClientRenderTargets.
//			Called by the engine in material system shutdown.
// Input  :  - 
//-----------------------------------------------------------------------------
void CBaseClientRenderTargets::ShutdownClientRenderTargets()
{
	// Water effects
	m_WaterReflectionTexture.Shutdown();
	m_WaterRefractionTexture.Shutdown();

	// Monitors
	m_CameraTexture.Shutdown();

#ifdef EZ2_VR
	m_EZ2VRMirrorMaterial.Shutdown();
	m_EZ2VREyeTextures[0].Shutdown();
	m_EZ2VREyeTextures[1].Shutdown();
#endif
}

#ifdef EZ2_VR
ITexture* CBaseClientRenderTargets::GetEZ2VREyeTexture( int eye )
{
	if ( eye < 0 || eye > 1 )
		return NULL;
	return m_EZ2VREyeTextures[eye];
}

IMaterial* CBaseClientRenderTargets::GetEZ2VRMirrorMaterial()
{
	ITexture* left = GetEZ2VREyeTexture( 0 );
	if ( !left || left->IsError() )
		return NULL;

	if ( !m_EZ2VRMirrorMaterial.IsValid() )
	{
		KeyValues* materialKeys = new KeyValues( "UnlitGeneric" );
		materialKeys->SetString( "$basetexture", "_rt_EZ2VR_Left" );
		materialKeys->SetInt( "$ignorez", 1 );
		materialKeys->SetInt( "$nocull", 1 );
		materialKeys->SetInt( "$nofog", 1 );
		materialKeys->SetInt( "$vertexcolor", 0 );
		m_EZ2VRMirrorMaterial.Init( "ez2vr/desktop_mirror", materialKeys );

		IMaterial* material = m_EZ2VRMirrorMaterial;
		if ( !material || IsErrorMaterial( material ) )
		{
			m_EZ2VRMirrorMaterial.Shutdown();
			return NULL;
		}

		bool foundBaseTexture = false;
		IMaterialVar* baseTexture = material->FindVar(
			"$basetexture", &foundBaseTexture, false );
		if ( !foundBaseTexture || !baseTexture )
		{
			m_EZ2VRMirrorMaterial.Shutdown();
			return NULL;
		}
		baseTexture->SetTextureValue( left );
		material->Refresh();
		material->RecomputeStateSnapshots();
	}

	return m_EZ2VRMirrorMaterial;
}
#endif