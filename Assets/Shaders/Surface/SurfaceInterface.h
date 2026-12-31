// What the Surface function of a .surface file reads and gives, for the G-buffer and the forward template.

/** What Surface can read about its pixel */
struct SurfaceInput
{
    vec2 UV;
    vec3 WorldPos;
    // The normal of the shape in world space, with length 1
    vec3 Normal;
    // The vertex color
    vec3 Color;
    // Seconds. It stops when the simulation stops
    float Time;
};

/** What Surface gives. Each field has a default, so a surface sets only what it needs. */
struct SurfaceOutput
{
    vec3 Albedo;
    vec3 Normal;
    float Metal;
    float Roughness;
    // The light that the pixel gives by itself, also in the dark. It can be more than 1: that glows (GlowSubpass)
    vec3 Emissive;
    // How much the pixel covers what is behind it. Only for #pragma fling transparent and alpha_cutoff
    float Alpha;
};

/**
 * Turn the normal of a normal map (from -1 to 1) into a world normal for SurfaceOutput.Normal.
 * See http://www.thetenthplanet.de/archives/1180
 */
vec3 PerturbNormal(const SurfaceInput i, const vec3 tangentNormal)
{
    vec3 q1 = dFdx(i.WorldPos);
    vec3 q2 = dFdy(i.WorldPos);
    vec2 st1 = dFdx(i.UV);
    vec2 st2 = dFdy(i.UV);

    vec3 N = i.Normal;
    // A mesh with no texture coordinates has the same UV at each corner, so it has no tangent frame
    if (st1.s * st2.t - st2.s * st1.t == 0.0)
    {
        return normalize(N);
    }
    vec3 T = normalize(q1 * st2.t - q2 * st1.t);
    vec3 B = -normalize(cross(N, T));
    mat3 TBN = mat3(T, B, N);

    return normalize(TBN * tangentNormal);
}
