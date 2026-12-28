// The direct light of one point or directional light, in linear color. The diffuse and the specular part stay apart,
// because a transparent surface fades only the diffuse part.

struct DirLight
{
    vec4 DiffuseColor;
    vec4 Direction;
    float Intensity;
};

struct PointLight
{
    vec4 Color;
    vec4 Pos;
    float Intensity;
    float Range;
    // The first of its six layers in the point shadow map, or -1 when it casts no shadow
    int ShadowLayer;
};

struct Lit
{
    vec3 diffuse;
    vec3 specular;
};

// The fresnel value for non-metals (dielectrics)
// Page 9: "F0 of nonmetals is now a constant 0.04"
// http://blog.selfshadow.com/publications/s2013-shading-course/karis/s2013_pbs_epic_notes_v2.pdf
const float F0_NON_METAL = 0.04f;

// Need a minimum roughness for when spec distribution function denominator goes to zero
const float MIN_ROUGHNESS = 0.0000001f; // 6 zeros after decimal

#define PI 3.1415926535897932384626433832795

// Fresnel term - Schlick approx.
//
// v - View vector
// h - Half vector
// f0 - Value when l = n (full specular color)
//
// F(v,h,f0) = f0 + (1-f0)(1 - (v dot h))^5
vec3 Fresnel(vec3 v, vec3 h, vec3 f0)
{
    float VdotH = clamp(dot(v, h), 0.0, 1.0);
    return f0 + (1 - f0) * pow(1 - VdotH, 5);
}

float SpecDistribution(vec3 n, vec3 h, float roughness)
{
    float NdotH = clamp(dot(n, h), 0.0, 1.0);
    float NdotH2 = NdotH * NdotH;
    float a = roughness * roughness;
    float a2 = max(a * a, MIN_ROUGHNESS); // Applied after remap!

    // ((n dot h)^2 * (a^2 - 1) + 1). Can go to zero if roughness is 0 and NdotH is 1
    float denomToSquare = NdotH2 * (a2 - 1) + 1;
    return a2 / max(PI * denomToSquare * denomToSquare, 1e-12);
}

float GeometricShadowing(vec3 n, vec3 v, float roughness)
{
    // End result of remapping:
    float k = pow(roughness + 1, 2) / 8.0f;
    float NdotV = clamp(dot(n, v), 0.0, 1.0);
    return NdotV / (NdotV * (1 - k) + k);
}

vec3 MicrofacetBRDF(vec3 n, vec3 l, vec3 v, float roughness, vec3 specColor)
{
    vec3 h = normalize(v + l);

    float D = SpecDistribution(n, h, roughness);
    vec3 F = Fresnel(v, h, specColor); // This ranges from F0_NON_METAL to actual specColor based on metalness
    float G = GeometricShadowing(n, v, roughness) * GeometricShadowing(n, l, roughness);

    // Denominator dot products partially canceled by G()!
    // See page 16: http://blog.selfshadow.com/publications/s2012-shading-course/hoffman/s2012_pbs_physics_math_notes.pdf
    return (D * F * G) / (4 * max(max(dot(n, v), dot(n, l)), 1e-4));
}

// The light from one direction. albedo is in this once, and only in the diffuse part: a highlight has the color of
// the light, or of the metal
Lit ShadeDirection(vec3 n, vec3 toLight, vec3 toCam, vec3 albedo, float metal, float roughness, vec3 radiance)
{
    float diff = clamp(dot(n, toLight), 0.0, 1.0);
    vec3 spec = MicrofacetBRDF(n, toLight, toCam, roughness, mix(vec3(F0_NON_METAL), albedo, metal));
    // Reflected light doesn't diffuse
    vec3 balancedDiff = diff * ((1 - clamp(spec, 0.0, 1.0)) * (1 - metal));
    return Lit(balancedDiff * albedo * radiance, spec * radiance);
}

// Range-based attenuation function From Chris Cascioli
float Attenuate(float range, float dist)
{
    float att = clamp(1.0f - (dist * dist / (range * range)), 0.0, 1.0);
    // Soft falloff
    return att * att;
}
