#include "FlingIntegers.h"
#include "Model.h"

#define TINYOBJLOADER_IMPLEMENTATION
#include "Logger.h"
#include "ResourceManager.h"
#include "Strings/String.h"
#include "VulkanApp.h"

#include <tiny_obj_loader.h>

namespace Fling
{
    std::shared_ptr<Fling::Model> Model::Create(const AssetPath& t_Path)
    {
        return ResourceManager::LoadResource<Model>(t_Path);
    }

    std::shared_ptr<Fling::Model> Model::Quad()
    {
        std::vector<Vertex> Verts;

        float x = 0.0f;
        float y = 0.0f;

        // for (uint32 i = 0; i < 3; i++)
        {
            Vertex v0 = {};
            v0.Pos = {x + 1.0f, y + 1.0f, 0.0f};
            v0.TexCoord = {1.0f, 1.0f};
            v0.Color = {1.0f, 1.0f, 1.0f};
            v0.Normal = {0.0f, 0.0f, (float)1.0f};

            Vertex v1 = {};
            v1.Pos = {x, y + 1.0f, 0.0f};
            v1.TexCoord = {0.0f, 1.0f};
            v1.Color = {1.0f, 1.0f, 1.0f};
            v1.Normal = {0.0f, 0.0f, (float)1.0f};

            Vertex v2 = {};
            v2.Pos = {x, y, 0.0f};
            v2.TexCoord = {0.0f, 0.0f};
            v2.Color = {1.0f, 1.0f, 1.0f};
            v2.Normal = {0.0f, 0.0f, (float)1.0f};

            Vertex v3 = {};
            v3.Pos = {x + 1.0f, y, 0.0f};
            v3.TexCoord = {1.0f, 0.0f};
            v3.Color = {1.0f, 1.0f, 1.0f};
            v3.Normal = {0.0f, 0.0f, (float)1.0f};

            Verts.push_back(v0);
            Verts.push_back(v1);
            Verts.push_back(v2);
            Verts.push_back(v3);

            x += 1.0f;
            if (x > 1.0f)
            {
                x = 0.0f;
                y += 1.0f;
            }
        }

        // std::vector<uint32> indexBuffer = { 0,1,2, 2,3,0 };
        std::vector<uint32> indexBuffer = {2, 3, 0, 0, 1, 2};

        /*for (uint32 i = 0; i < 3; ++i)
        {
            uint32 indices[6] = { 0,1,2, 2,3,0 };
            for (uint32 index : indices)
            {
                indexBuffer.push_back(i * 4 + index);
            }
        }*/

        return ResourceManager::LoadResource<Model>(AssetPath("Fling_Primative_QUAD"), Verts, indexBuffer);
    }

    Model::Model(const AssetPath& t_Path) : Resource(t_Path)
    {
        LoadModel();
    }

    Model::Model(const AssetPath& t_Path, std::vector<Vertex>& t_Verts, std::vector<uint32> t_Indecies)
        : Resource(t_Path)
    {
        m_Verts = t_Verts;
        m_Indices = t_Indecies;

        CalculateVertexTangents(m_Verts.data(),
                                static_cast<uint32>(m_Verts.size()),
                                m_Indices.data(),
                                static_cast<uint32>(m_Indices.size()));
        CalculateLocalBounds();
        CreateBuffers();
    }

    Model::~Model()
    {
        // #TODO Make the buffer allocations from a pool allocator instead of new's and deletes
        delete m_VertexBuffer;
        delete m_IndexBuffer;
    }

    void Model::LoadModel()
    {
        const String FilePath = GetFilepathReleativeToAssets();
        tinyobj::attrib_t attrib;
        std::vector<tinyobj::shape_t> shapes;
        std::vector<tinyobj::material_t> materials;
        String warn;
        String err;

        // Load the model from tiny obj
        if (!tinyobj::LoadObj(&attrib, &shapes, &materials, &warn, &err, FilePath.c_str()))
        {
            F_LOG_ERROR("Failed to load model: {} {}", warn, err);

            return;
        }

        // An OBJ file can leave out normals and texture coordinates (index -1), and a face can name an element
        // that the file does not have
        auto Has = [](const std::vector<tinyobj::real_t>& t_Values, const int t_Index, const size_t t_Size)
        {
            return t_Index >= 0 && static_cast<size_t>(t_Index) < t_Values.size() / t_Size;
        };
        auto Position = [&attrib](const tinyobj::index_t& t_Index)
        {
            return glm::vec3(attrib.vertices[3 * t_Index.vertex_index + 0],
                             attrib.vertices[3 * t_Index.vertex_index + 1],
                             attrib.vertices[3 * t_Index.vertex_index + 2]);
        };

        // Parse all shapes to get the verts and indecies of this object
        size_t BadTriangles = 0;
        for (const tinyobj::shape_t& shape : shapes)
        {
            // tiny obj makes triangles of all faces
            for (size_t First = 0; First + 3 <= shape.mesh.indices.size(); First += 3)
            {
                const tinyobj::index_t* Triangle = &shape.mesh.indices[First];
                if (!Has(attrib.vertices, Triangle[0].vertex_index, 3) ||
                    !Has(attrib.vertices, Triangle[1].vertex_index, 3) ||
                    !Has(attrib.vertices, Triangle[2].vertex_index, 3))
                {
                    ++BadTriangles;
                    continue;
                }

                // The normal of a vertex that the file gives none
                glm::vec3 FaceNormal = glm::cross(Position(Triangle[1]) - Position(Triangle[0]),
                                                  Position(Triangle[2]) - Position(Triangle[0]));
                if (glm::dot(FaceNormal, FaceNormal) > 0.0f)
                {
                    FaceNormal = glm::normalize(FaceNormal);
                }

                for (size_t Corner = 0; Corner < 3; ++Corner)
                {
                    const tinyobj::index_t& index = Triangle[Corner];
                    Vertex vertex = {};
                    vertex.Pos = Position(index);
                    vertex.Normal = FaceNormal;
                    if (Has(attrib.normals, index.normal_index, 3))
                    {
                        vertex.Normal = {attrib.normals[3 * index.normal_index + 0],
                                         attrib.normals[3 * index.normal_index + 1],
                                         attrib.normals[3 * index.normal_index + 2]};
                    }
                    if (Has(attrib.texcoords, index.texcoord_index, 2))
                    {
                        vertex.TexCoord = {attrib.texcoords[2 * index.texcoord_index + 0],
                                           attrib.texcoords[2 * index.texcoord_index + 1]};
                    }
                    vertex.Color = {1.0f, 1.0f, 1.0f};

                    m_Verts.push_back(vertex);
                    m_Indices.push_back(static_cast<uint32>(m_Indices.size()));
                }
            }
        }
        if (BadTriangles > 0)
        {
            F_LOG_ERROR("{}: left out {} triangles that name a vertex the file does not have", FilePath, BadTriangles);
        }

        // Calculate our tangent vectors for this model
        CalculateVertexTangents(m_Verts.data(),
                                static_cast<uint32>(m_Verts.size()),
                                m_Indices.data(),
                                static_cast<uint32>(m_Indices.size()));

        CalculateLocalBounds();
        CreateBuffers();
    }

    void Model::CalculateLocalBounds()
    {
        m_LocalBounds = Aabb{};
        for (const Vertex& Vert : m_Verts)
        {
            m_LocalBounds.Add(Vert.Pos);
        }
    }

    void Model::CreateBuffers()
    {
        // Under --null-render there is no GPU device. Keep the CPU vertex and index data only.
        // A model with no triangle has no buffers (Vulkan has no buffer of size 0), and no pass draws it.
        if (!VulkanApp::Get().HasDevice() || m_Indices.empty())
        {
            return;
        }

        // Create vertex buffer
        VkDeviceSize VertBufferSize = sizeof(m_Verts[0]) * m_Verts.size();
        // We use a staging buffer to get to a more optimial memory layout for the GPU
        Buffer VertexStagingBuffer(VertBufferSize,
                                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                   m_Verts.data());
        m_VertexBuffer = new Buffer(VertBufferSize,
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        Buffer::CopyBuffer(&VertexStagingBuffer, m_VertexBuffer, VertBufferSize);

        // Create Index buffer
        VkDeviceSize IndexBufferSize = sizeof(m_Indices[0]) * GetIndexCount();
        Buffer IndexStagingBuffer(IndexBufferSize,
                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  m_Indices.data());
        m_IndexBuffer = new Buffer(IndexBufferSize,
                                   VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        Buffer::CopyBuffer(&IndexStagingBuffer, m_IndexBuffer, IndexBufferSize);
    }

    void Model::CalculateVertexTangents(Vertex* verts, uint32 numVerts, uint32* indices, uint32 numIndices)
    {
        // Calculate tangents one whole triangle at a time
        for (size_t i = 0; i < numVerts;)
        {
            // Grab indices and vertices of first triangle
            uint32 i1 = indices[i++];
            uint32 i2 = indices[i++];
            uint32 i3 = indices[i++];
            Vertex* v1 = &verts[i1];
            Vertex* v2 = &verts[i2];
            Vertex* v3 = &verts[i3];

            // Calculate vectors relative to triangle positions
            float x1 = v2->Pos.x - v1->Pos.x;
            float y1 = v2->Pos.y - v1->Pos.y;
            float z1 = v2->Pos.z - v1->Pos.z;

            float x2 = v3->Pos.x - v1->Pos.x;
            float y2 = v3->Pos.y - v1->Pos.y;
            float z2 = v3->Pos.z - v1->Pos.z;

            // Do the same for vectors relative to triangle uv's
            float s1 = v2->TexCoord.x - v1->TexCoord.x;
            float t1 = v2->TexCoord.y - v1->TexCoord.y;

            float s2 = v3->TexCoord.x - v1->TexCoord.x;
            float t2 = v3->TexCoord.y - v1->TexCoord.y;

            // Create vectors for tangent calculation
            float r = 1.0f / (s1 * t2 - s2 * t1);

            float tx = (t2 * x1 - t1 * x2) * r;
            float ty = (t2 * y1 - t1 * y2) * r;
            float tz = (t2 * z1 - t1 * z2) * r;

            // Adjust tangents of each vert of the triangle
            v1->Tangent.x += tx;
            v1->Tangent.y += ty;
            v1->Tangent.z += tz;

            v2->Tangent.x += tx;
            v2->Tangent.y += ty;
            v2->Tangent.z += tz;

            v3->Tangent.x += tx;
            v3->Tangent.y += ty;
            v3->Tangent.z += tz;
        }

        // Ensure all of the tangents are orthogonal to the normals
        for (size_t i = 0; i < numVerts; i++)
        {
            // Tangent = Normal ( T - N * Dot( N, T ) )
            glm::vec3 norm = verts[i].Normal;
            glm::vec3 tan = verts[i].Tangent;

            tan = glm::normalize(tan - norm * glm::dot(norm, tan));
            verts[i].Tangent = tan;
        }
    }
} // namespace Fling