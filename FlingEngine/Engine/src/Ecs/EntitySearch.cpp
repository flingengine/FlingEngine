#include "Components/Name.hpp"
#include "Ecs/EntitySearch.h"
#include "MathUtils.h"

#include <algorithm>
#include <memory>
#include <span>

#if WITH_DEV_TOOLS
namespace Fling
{
    EntitySearchResult FindEntities(const EntityStorage& t_Storage, const EntitySearch& t_Search)
    {
        const Detail::NativeStorage& Native = t_Storage.Native();
        const Detail::ComponentId NameId = Detail::ComponentIdOf<NameComponent>();
        const bool bByName = !t_Search.Named.IsNone() || !t_Search.NamePart.empty();

        // An archetype has all the types of its entities, except the Sparse ones
        std::vector<Detail::ComponentId> Required;
        std::vector<Detail::ComponentId> Sparse;
        for (const TypeDesc* Type : t_Search.With)
        {
            const Detail::ComponentId Id = Type->StorageId();
            const bool bSparse = Detail::NativeStorage::Ops(Id).Storage == ComponentStorage::Sparse;
            (bSparse ? Sparse : Required).push_back(Id);
        }
        if (bByName)
        {
            Required.push_back(NameId);
        }

        const auto NameMatches = [&t_Search](const Name t_Name)
        {
            return t_Search.Named.IsNone() ? t_Name.ToView().find(t_Search.NamePart) != StringView::npos
                                           : t_Name == t_Search.Named;
        };
        EntitySearchResult Out;
        for (const std::unique_ptr<Detail::Archetype>& Each : Native.Archetypes())
        {
            if (Each->EntityCount == 0 || !Each->Matches(Required, {}))
            {
                continue;
            }
            for (const Detail::Chunk* Chunk : Each->Chunks)
            {
                const std::span<const Entity> Entities(Chunk->Entities, Chunk->Count);
                if (!bByName && Sparse.empty())
                {
                    Out.Entities.insert(Out.Entities.end(), Entities.begin(), Entities.end());
                    continue;
                }
                const NameComponent* Names =
                    bByName ? reinterpret_cast<const NameComponent*>(Chunk->Columns[Each->ColumnOf(NameId)]) : nullptr;
                for (size_t Row = 0; Row < Entities.size(); ++Row)
                {
                    if ((Names == nullptr || NameMatches(Names[Row].Name)) &&
                        std::all_of(Sparse.begin(),
                                    Sparse.end(),
                                    [&](const Detail::ComponentId t_Id) { return Native.Has(Entities[Row], t_Id); }))
                    {
                        Out.Entities.push_back(Entities[Row]);
                    }
                }
            }
        }

        // Only the part that was asked for is put in order: a sort of a big world costs more than the walk
        Out.Total = Out.Entities.size();
        const uint64 First = Math::Min(t_Search.Skip, Out.Total);
        const uint64 Last = First + Math::Min(t_Search.Limit, Out.Total - First);
        const auto Begin = Out.Entities.begin();
        if (First != Last)
        {
            if (First != 0)
            {
                std::nth_element(Begin, Begin + First, Out.Entities.end());
            }
            std::partial_sort(Begin + First, Begin + Last, Out.Entities.end());
        }
        Out.Entities = std::vector<Entity>(Begin + First, Begin + Last);
        return Out;
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
