#include "ReShade.fxh"

// RLM7 contains exactly one alpha-composited image: first-person hand + HUD, 1920x1080 RGBA8.
// Minecraft world color and Minecraft depth are intentionally not captured, transported or sampled.
texture2D RLMCOverlayTex { Width = 1920; Height = 1080; Format = RGBA8; };
sampler2D RLMCOverlaySampler { Texture = RLMCOverlayTex; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = NONE; AddressU = CLAMP; AddressV = CLAMP; };

float4 PS_RLMC_HudHand(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    float4 game = tex2D(ReShade::BackBuffer, texcoord);
    float4 overlay = tex2D(RLMCOverlaySampler, texcoord);
    float alpha = saturate(overlay.a);
    float3 rgb = overlay.rgb * alpha + game.rgb * (1.0 - alpha);
    return float4(rgb, game.a);
}

technique RLMC_HUD_And_Hand
{
    pass
    {
        VertexShader = PostProcessVS;
        PixelShader = PS_RLMC_HudHand;
    }
}
