// The view volume in clusters: tiles of the screen, cut into slices of depth. Each cluster lists the point lights that
// can reach it (Lighting/cluster.comp). The same numbers are in SceneLighting.cpp.

#define CLUSTER_X 16
#define CLUSTER_Y 9
#define CLUSTER_Z 24
// The count, then at most CLUSTER_STRIDE - 1 light indices
#define CLUSTER_STRIDE 256

// The depth (distance along the view axis) where slice t_Slice starts. Slices grow with the distance
float ClusterSliceDepth(uint slice, float nearDepth, float farDepth)
{
    return nearDepth * pow(farDepth / nearDepth, float(slice) / float(CLUSTER_Z));
}
