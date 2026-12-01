// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: conduit_blueprint_mpi_mesh.cpp
///
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// std lib includes
//-----------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <map>
#include <numeric>
#include <set>
#include <tuple>
#include <vector>
#include <cmath>

//-----------------------------------------------------------------------------
// conduit includes
//-----------------------------------------------------------------------------
#include "conduit_blueprint_mesh.hpp"
#include "conduit_blueprint_mesh_utils.hpp"
#include "conduit_blueprint_mpi_mesh.hpp"
#include "conduit_blueprint_mpi_mesh_flatten.hpp"
#include "conduit_blueprint_mpi_mesh_partition.hpp"
#include "conduit_blueprint_mpi_mesh_utils.hpp"
#include "conduit_blueprint_mesh_utils.hpp"
#include "conduit_blueprint_o2mrelation.hpp"
#include "conduit_blueprint_o2mrelation_iterator.hpp"
#include "conduit_relay_mpi.hpp"
#include <assert.h>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <list>
// access conduit blueprint mesh utilities
namespace bputils = conduit::blueprint::mesh::utils;

#include "conduit_blueprint_mpi_mesh.hpp"

//-----------------------------------------------------------------------------
// -- begin conduit --
//-----------------------------------------------------------------------------
namespace conduit
{

//-----------------------------------------------------------------------------
// -- begin conduit::blueprint --
//-----------------------------------------------------------------------------
namespace blueprint
{

//-----------------------------------------------------------------------------
// -- begin conduit::blueprint::mpi --
//-----------------------------------------------------------------------------
namespace mpi
{

//-----------------------------------------------------------------------------
// -- begin conduit::blueprint::mesh --
//-----------------------------------------------------------------------------

namespace mesh
{
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// detail namespace for internal helpers
//-----------------------------------------------------------------------------
namespace detail
{

// Sorted vertex-id pair for an edge in the local topology.
using LocalEdge = std::pair<index_t, index_t>;

// Sorted pair of positions into a neighbor adjset group's values array; this
// lets two ranks compare the same shared edge without sharing global ids.
using NeighborEdgeKey = std::array<index_t, 2>;

// Sorted vertex-id list for a face in the local topology.
using LocalFace = std::vector<index_t>;

// Sorted list of positions into a neighbor adjset group's values array; this
// is the variable-length face equivalent of NeighborEdgeKey.
using NeighborFaceKey = std::vector<index_t>;

// A confirmed or candidate edge match, keyed by neighbor domain and that
// neighbor's local adjset-value positions.
using MatchedEdge = std::pair<index_t, NeighborEdgeKey>;

// A confirmed or candidate face match, keyed by neighbor domain and that
// neighbor's local adjset-value positions.
using MatchedFace = std::pair<index_t, NeighborFaceKey>;

// The following Info structs are for bookkeeping during the boundary
// topology generation. If an edge (2D) or face (3D) only exists on one
// element of a local domain, it is either part of the boundary or shared
// with a remote domain. The boundary generation figures out which ones
// are shared, and the remaining ones form the boundary. These structs are
// used in the functions to figure out which is which.

// 2D boundary-generation scratch data. candidate_shared_edges maps each
// singly-used local edge to possible neighbor-domain matches, while
// shareable_edges_by_neighbor is the inverse form sent through MPI.
struct EdgeSharingInfo
{
    std::map<LocalEdge, std::set<MatchedEdge>> candidate_shared_edges;
    std::map<index_t, std::set<NeighborEdgeKey>> shareable_edges_by_neighbor;
};

// 3D face counting result. face_count detects locally interior faces, and
// face_to_subelem_id preserves the original subelement id needed when emitting
// a boundary topology.
struct FaceCountInfo
{
    std::map<LocalFace, index_t> face_count;
    std::map<LocalFace, index_t> face_to_subelem_id;
};

// 3D boundary-generation scratch data. candidate_shared_faces maps each
// singly-used local face to possible neighbor-domain matches, while
// shareable_faces_by_neighbor is the inverse form sent through MPI.
struct FaceSharingInfo
{
    std::map<LocalFace, std::set<MatchedFace>> candidate_shared_faces;
    std::map<index_t, std::set<NeighborFaceKey>> shareable_faces_by_neighbor;
};

// Pairwise vertex adjset lookups used by generate_boundary. vertex_neighbors
// records which domains share each local vertex; neighbor_vertex_pos records
// the position of each local vertex in each neighbor's adjset values list.
struct PairwiseVertexAdjInfo
{
    std::map<index_t, std::set<index_t>> vertex_neighbors;
    std::map<index_t, std::map<index_t, index_t>> neighbor_vertex_pos;
};

// Gather variable-length index_t payloads from all ranks into one concatenated
// vector. The edge and face matching handshakes use this for request/response
// records, so empty ranks can still participate in the collective.
std::vector<index_t>
allgather_index_vector(const std::vector<index_t> &local, MPI_Comm comm)
{
    int comm_size = 1;
    MPI_Comm_size(comm, &comm_size);
    const MPI_Datatype mpi_index_t =
        conduit::relay::mpi::conduit_dtype_to_mpi_dtype(DataType::index_t(1));

    int local_count = static_cast<int>(local.size());
    std::vector<int> counts(static_cast<std::size_t>(comm_size), 0);
    MPI_Allgather(&local_count, 1, MPI_INT,
                  counts.data(), 1, MPI_INT, comm);

    std::vector<int> offsets(static_cast<std::size_t>(comm_size), 0);
    int total_count = 0;
    for(int i = 0; i < comm_size; ++i)
    {
        offsets[static_cast<std::size_t>(i)] = total_count;
        total_count += counts[static_cast<std::size_t>(i)];
    }

    std::vector<index_t> gathered(static_cast<std::size_t>(total_count));
    MPI_Allgatherv(local.empty() ? nullptr : local.data(),
                   local_count,
                   mpi_index_t,
                   gathered.empty() ? nullptr : gathered.data(),
                   counts.data(),
                   offsets.data(),
                   mpi_index_t,
                   comm);
    return gathered;
}

// Create an orientation-independent edge key in neighbor-local adjset-value
// coordinates for use in edge matching.
NeighborEdgeKey
make_neighbor_edge_key(index_t p0, index_t p1)
{
    return (p0 < p1) ? NeighborEdgeKey{{p0, p1}} : NeighborEdgeKey{{p1, p0}};
}

// Append one fixed-width edge match request/response record:
// source domain, destination domain, and the neighbor-local edge key.
void
append_neighbor_edge_message(index_t src_domain,
                             index_t dst_domain,
                             const NeighborEdgeKey &edge,
                             std::vector<index_t> &packed)
{
    packed.push_back(src_domain);
    packed.push_back(dst_domain);
    packed.push_back(edge[0]);
    packed.push_back(edge[1]);
}

// Read the edge key portion of a fixed-width edge match record; callers read
// the source and destination domains from the first two packed entries.
NeighborEdgeKey
read_neighbor_edge_message(const std::vector<index_t> &packed, std::size_t offset)
{
    return NeighborEdgeKey{{packed[offset + 2], packed[offset + 3]}};
}

// Append one variable-width face match request/response record:
// source domain, destination domain, face vertex count, then the
// neighbor-local face key.
void
append_neighbor_face_message(index_t src_domain,
                             index_t dst_domain,
                             const NeighborFaceKey &face,
                             std::vector<index_t> &packed)
{
    packed.push_back(src_domain);
    packed.push_back(dst_domain);
    packed.push_back(static_cast<index_t>(face.size()));
    packed.insert(packed.end(), face.begin(), face.end());
}

// Read the face key portion of a variable-width face match record and,
// optionally, return the offset of the next packed record.
NeighborFaceKey
read_neighbor_face_message(const std::vector<index_t> &packed,
                           std::size_t offset,
                           std::size_t *next_offset = nullptr)
{
    const std::size_t nverts = static_cast<std::size_t>(packed[offset + 2]);
    NeighborFaceKey face(nverts);
    std::copy(packed.begin() + static_cast<std::ptrdiff_t>(offset + 3),
              packed.begin() + static_cast<std::ptrdiff_t>(offset + 3 + nverts),
              face.begin());
    if(next_offset != nullptr)
    {
        *next_offset = offset + 3 + nverts;
    }
    return face;
}

// Build pairwise vertex-sharing lookup tables from vertex-associated adjset
// groups for one topology. generate_boundary uses the result to translate
// local edge/face vertices into neighbor-local adjset positions before the MPI
// match handshake.
PairwiseVertexAdjInfo
build_pairwise_vertex_adj_info(const conduit::Node &mesh,
                               const std::string &topo_name)
{
    PairwiseVertexAdjInfo info;
    if(!mesh.has_path("adjsets"))
    {
        return info;
    }

    const conduit::Node &adjsets = mesh.fetch_existing("adjsets");
    conduit::NodeConstIterator adjset_itr = adjsets.children();
    while(adjset_itr.has_next())
    {
        const conduit::Node &adjset = adjset_itr.next();
        if(!adjset.has_path("association") ||
           !adjset.has_path("topology") ||
           adjset.fetch_existing("association").as_string() != "vertex" ||
           adjset.fetch_existing("topology").as_string() != topo_name ||
           !adjset.has_path("groups"))
        {
            continue;
        }

        const conduit::Node &groups = adjset.fetch_existing("groups");
        conduit::NodeConstIterator group_itr = groups.children();
        while(group_itr.has_next())
        {
            const conduit::Node &group = group_itr.next();
            if(!group.has_path("neighbors") || !group.has_path("values"))
            {
                continue;
            }

            const auto neighbors_acc = group.fetch_existing("neighbors").as_index_t_accessor();
            if(neighbors_acc.number_of_elements() != 1)
            {
                continue;
            }
            const index_t neighbor = neighbors_acc[0];

            const auto values = group.fetch_existing("values").as_index_t_accessor();
            for(index_t vi = 0; vi < values.number_of_elements(); ++vi)
            {
                const index_t vertex = values[vi];
                info.vertex_neighbors[vertex].insert(neighbor);
                info.neighbor_vertex_pos[neighbor].emplace(vertex, vi);
            }
        }
    }

    return info;
}

// Return the intersection of two sorted neighbor-domain sets.
std::set<index_t>
intersect_neighbors(const std::set<index_t> &a,
                    const std::set<index_t> &b)
{
    std::set<index_t> result;
    std::set_intersection(a.begin(), a.end(),
                          b.begin(), b.end(),
                          std::inserter(result, result.begin()));
    return result;
}

// Find which domains share ALL vertices of a face/edge by intersecting the
// neighbor sets of each vertex. Returns empty if any vertex lacks adjacency
// data or if no domain shares all vertices.
std::set<index_t>
intersect_neighbors_for_vertices(const PairwiseVertexAdjInfo &info,
                                 const std::vector<index_t> &verts)
{
    std::set<index_t> result;
    bool first = true;
    for(const index_t v : verts)
    {
        auto it = info.vertex_neighbors.find(v);
        if(it == info.vertex_neighbors.end())
        {
            return std::set<index_t>();
        }
        if(first)
        {
            result = it->second;
            first = false;
        }
        else
        {
            result = intersect_neighbors(result, it->second);
            if(result.empty())
            {
                return result;
            }
        }
    }
    return result;
}

//-----------------------------------------------------------------------------
// Generate a stable adjset group name from the sorted local and neighbor domain
// ids. normalize_adjset_groups uses this when rewriting list-format or
// duplicated groups into object-format Blueprint groups.
//-----------------------------------------------------------------------------
std::string
canonical_adjset_group_name(index_t domain_id,
                            const std::set<index_t>& neighbors)
{
    std::set<index_t> domains;
    domains.insert(domain_id);
    domains.insert(neighbors.begin(), neighbors.end());

    std::ostringstream oss;
    oss << "group";
    for(std::set<index_t>::const_iterator it = domains.begin();
        it != domains.end(); ++it)
    {
        oss << "_" << (*it);
    }
    return oss.str();
}

//-----------------------------------------------------------------------------
// Normalize adjset groups after to_polytopal repartitioning: merge duplicates,
// sort spatially, and rewrite groups using canonical names. This keeps adjsets
// produced from partitioned chunks in a consistent object-format layout.
//-----------------------------------------------------------------------------
void
normalize_adjset_groups(conduit::Node& mesh_data)
{
    if(!mesh_data.has_path("adjsets"))
    {
        return;
    }

    const index_t domain_id =
        mesh_data.has_path("state/domain_id")
            ? mesh_data.fetch_existing("state/domain_id").to_index_t()
            : 0;

    conduit::Node& adjsets = mesh_data["adjsets"];
    const std::vector<std::string> adjset_names = adjsets.child_names();

    for(std::vector<std::string>::const_iterator adjset_it = adjset_names.begin();
        adjset_it != adjset_names.end(); ++adjset_it)
    {
        conduit::Node& adjset = adjsets[*adjset_it];
        if(!adjset.has_child("groups"))
        {
            continue;
        }

        conduit::Node& groups = adjset["groups"];
        bool needs_merge = groups.dtype().is_list();

        // Check if any group has src_chunk (indicates need for normalization)
        if(!needs_merge)
        {
            const std::vector<std::string> group_names = groups.child_names();
            for(std::vector<std::string>::const_iterator group_it = group_names.begin();
                group_it != group_names.end(); ++group_it)
            {
                if(groups[*group_it].has_child("src_chunk"))
                {
                    needs_merge = true;
                    break;
                }
            }
        }

        if(!needs_merge)
        {
            continue;
        }

        // Temporary accumulator for one canonical output group while duplicate
        // or list-format input groups are being merged.
        struct NormalizedAdjsetGroup
        {
            std::set<index_t> neighbors;
            std::set<index_t> values_set;
            std::vector<index_t> values_vec;
        };

        std::map<std::string, NormalizedAdjsetGroup> merged_groups;

        // Lambda to merge a single group
        auto merge_group = [&](const conduit::Node& group, const std::string& /*source_name*/)
        {
            if(!group.has_child("neighbors") || !group.has_child("values"))
            {
                return;
            }

            const auto neighbors_acc = group["neighbors"].as_index_t_accessor();
            std::set<index_t> neighbors;
            for(index_t i = 0; i < neighbors_acc.number_of_elements(); ++i)
            {
                neighbors.insert(neighbors_acc[i]);
            }

            const std::string group_name =
                canonical_adjset_group_name(domain_id, neighbors);
            NormalizedAdjsetGroup& merged = merged_groups[group_name];

            // Insert neighbors (will be deduplicated by the set)
            merged.neighbors.insert(neighbors.begin(), neighbors.end());

            const auto values_acc = group["values"].as_index_t_accessor();

            // Accumulate unique values
            for(index_t i = 0; i < values_acc.number_of_elements(); ++i)
            {
                merged.values_set.insert(values_acc[i]);
            }
        };

        // Process groups (handle both list and object format)
        if(groups.dtype().is_list())
        {
            for(index_t i = 0; i < groups.number_of_children(); ++i)
            {
                std::ostringstream oss;
                oss << "list_index_" << i;
                merge_group(groups.child(i), oss.str());
            }
        }
        else
        {
            const std::vector<std::string> group_names = groups.child_names();
            for(std::vector<std::string>::const_iterator group_it = group_names.begin();
                group_it != group_names.end(); ++group_it)
            {
                merge_group(groups[*group_it], *group_it);
            }
        }

        // Get coordinate arrays for spatial sorting
        const conduit::Node* xnode = nullptr;
        const conduit::Node* ynode = nullptr;
        const conduit::Node* znode = nullptr;

        if(adjset.has_child("topology"))
        {
            const std::string topo_name = adjset["topology"].as_string();
            if(mesh_data.has_path("topologies/" + topo_name))
            {
                const conduit::Node& topo = mesh_data["topologies/" + topo_name];
                if(topo.has_child("coordset"))
                {
                    const std::string coordset_name = topo["coordset"].as_string();
                    const std::string values_path =
                        "coordsets/" + coordset_name + "/values";

                    if(mesh_data.has_path(values_path + "/x"))
                    {
                        const conduit::Node* cand =
                            mesh_data.fetch_ptr(values_path + "/x");
                        if(cand != nullptr && !cand->dtype().is_empty())
                        {
                            xnode = cand;
                        }
                    }
                    if(mesh_data.has_path(values_path + "/y"))
                    {
                        const conduit::Node* cand =
                            mesh_data.fetch_ptr(values_path + "/y");
                        if(cand != nullptr && !cand->dtype().is_empty())
                        {
                            ynode = cand;
                        }
                    }
                    if(mesh_data.has_path(values_path + "/z"))
                    {
                        const conduit::Node* cand =
                            mesh_data.fetch_ptr(values_path + "/z");
                        if(cand != nullptr && !cand->dtype().is_empty())
                        {
                            znode = cand;
                        }
                    }
                }
            }
        }

        // Convert sets to vectors and sort spatially if coordinates are available
        for(std::map<std::string, NormalizedAdjsetGroup>::iterator group_it =
                merged_groups.begin();
            group_it != merged_groups.end(); ++group_it)
        {
            group_it->second.values_vec.assign(group_it->second.values_set.begin(),
                                               group_it->second.values_set.end());

            if(xnode != nullptr)
            {
                std::stable_sort(group_it->second.values_vec.begin(),
                               group_it->second.values_vec.end(),
                               [&](index_t a, index_t b)
                {
                    const auto x_acc = xnode->as_float64_accessor();
                    const double ax = x_acc[a];
                    const double bx = x_acc[b];
                    if(ax != bx)
                    {
                        return ax < bx;
                    }

                    if(ynode != nullptr)
                    {
                        const auto y_acc = ynode->as_float64_accessor();
                        const double ay = y_acc[a];
                        const double by = y_acc[b];
                        if(ay != by)
                        {
                            return ay < by;
                        }
                    }

                    if(znode != nullptr)
                    {
                        const auto z_acc = znode->as_float64_accessor();
                        const double az = z_acc[a];
                        const double bz = z_acc[b];
                        if(az != bz)
                        {
                            return az < bz;
                        }
                    }

                    return a < b;
                });
            }
        }

        // Build normalized adjset with canonical group names
        conduit::Node normalized_adjset;
        normalized_adjset.set(adjset);
        normalized_adjset.remove("groups");
        normalized_adjset["groups"].set(conduit::DataType::object());

        for(std::map<std::string, NormalizedAdjsetGroup>::const_iterator group_it =
                merged_groups.begin();
            group_it != merged_groups.end(); ++group_it)
        {
            conduit::Node& group = normalized_adjset["groups"][group_it->first];
            std::vector<index_t> neighbors_vec(group_it->second.neighbors.begin(),
                                               group_it->second.neighbors.end());
            group["neighbors"].set(neighbors_vec);
            group["values"].set(group_it->second.values_vec);
        }

        adjset.set(normalized_adjset);
    }
}

// Initialize fields common to the generated boundary topologies. The 2D and 3D
// emit helpers fill in the element connectivity after this.
void
initialize_boundary_topology(conduit::Node &boundary_topo,
                             const std::string &coordset_name,
                             const std::string &shape_name)
{
    boundary_topo["type"].set("unstructured");
    boundary_topo["coordset"].set(coordset_name);
    boundary_topo["elements/shape"].set(shape_name);
}

// Count orientation-independent local polygon edges. Edges with count one are
// potential physical boundaries unless the MPI neighbor handshake proves they
// are shared with another domain.
std::map<LocalEdge, index_t>
count_local_edges(const conduit::Node &elements)
{
    const auto conn_acc = elements.fetch_existing("connectivity").as_index_t_accessor();
    const auto size_acc = elements.fetch_existing("sizes").as_index_t_accessor();
    const auto offset_acc = elements.fetch_existing("offsets").as_index_t_accessor();

    const index_t num_elems = size_acc.number_of_elements();
    std::map<LocalEdge, index_t> edge_count;
    for(index_t ei = 0; ei < num_elems; ++ei)
    {
        const index_t elem_size = size_acc[ei];
        const index_t elem_offset = offset_acc[ei];
        for(index_t vi = 0; vi < elem_size; ++vi)
        {
            const index_t v0 = conn_acc[elem_offset + vi];
            const index_t v1 = conn_acc[elem_offset + ((vi + 1) % elem_size)];
            const LocalEdge edge =
                (v0 < v1) ? LocalEdge(v0, v1) : LocalEdge(v1, v0);
            edge_count[edge]++;
        }
    }

    return edge_count;
}

// For each locally singly-used edge, use vertex adjset information to find
// neighbor domains that contain both vertices and encode the candidate edge in
// that neighbor's adjset-value coordinates.
EdgeSharingInfo
find_candidate_shared_edges(const std::map<LocalEdge, index_t> &edge_count,
                            const PairwiseVertexAdjInfo &pairwise_adj_info)
{
    EdgeSharingInfo info;
    for(const auto &entry : edge_count)
    {
        // Only process edges used by exactly one local element. Edges with
        // count == 2 are interior (shared by two local elements), so they
        // cannot be domain boundaries. Edges with count == 1 are candidates
        // for either physical boundaries or inter-domain boundaries.
        if(entry.second != 1)
        {
            continue;
        }

        auto v0_it = pairwise_adj_info.vertex_neighbors.find(entry.first.first);
        auto v1_it = pairwise_adj_info.vertex_neighbors.find(entry.first.second);
        if(v0_it != pairwise_adj_info.vertex_neighbors.end() &&
           v1_it != pairwise_adj_info.vertex_neighbors.end())
        {
            // Find neighbor domains that share both vertices of this edge.
            // If a neighbor shares both vertices, the edge is the
            // inter-domain boundary with that neighbor.
            const std::set<index_t> common_neighbors =
                intersect_neighbors(v0_it->second, v1_it->second);
            for(const index_t nbr : common_neighbors)
            {
                auto pos_map_it = pairwise_adj_info.neighbor_vertex_pos.find(nbr);
                if(pos_map_it == pairwise_adj_info.neighbor_vertex_pos.end())
                {
                    continue;
                }

                const auto p0_it = pos_map_it->second.find(entry.first.first);
                const auto p1_it = pos_map_it->second.find(entry.first.second);
                if(p0_it == pos_map_it->second.end() || p1_it == pos_map_it->second.end())
                {
                    continue;
                }

                const NeighborEdgeKey edge_key =
                    make_neighbor_edge_key(p0_it->second, p1_it->second);
                info.candidate_shared_edges[entry.first].insert(std::make_pair(nbr, edge_key));
                info.shareable_edges_by_neighbor[nbr].insert(edge_key);
            }
        }
    }

    return info;
}

// Confirm 2D shared-edge candidates with a two-phase all-rank MPI handshake.
// A rank sends edge keys to candidate neighbors; a candidate is accepted
// only when the destination rank has the same key pointed back at the
// requester.
std::set<MatchedEdge>
exchange_matched_edges(index_t local_domain,
                       const std::map<index_t, std::set<NeighborEdgeKey>> &shareable_edges_by_neighbor,
                       MPI_Comm comm)
{
    // Phase 1: Broadcast candidate edges to all ranks.
    // Each rank sends: "I have edge X that might be shared with domain Y."
    std::vector<index_t> requests;
    for(const auto &entry : shareable_edges_by_neighbor)
    {
        for(const auto &edge_key : entry.second)
        {
            append_neighbor_edge_message(local_domain, entry.first, edge_key, requests);
        }
    }
    const std::vector<index_t> all_requests = allgather_index_vector(requests, comm);

    const std::size_t tuple_size = 4u;
    if((all_requests.size() % tuple_size) != 0u)
    {
        CONDUIT_ERROR("MPI generate_boundary gathered malformed edge requests.");
    }

    // Phase 2: Process requests and send responses.
    // Only respond if we also have the same edge as a boundary candidate.
    // This ensures both domains agree the edge is shared.
    std::vector<index_t> responses;
    for(std::size_t offset = 0; offset < all_requests.size(); offset += tuple_size)
    {
        const index_t src_domain = all_requests[offset];
        const index_t dst_domain = all_requests[offset + 1];
        if(dst_domain != local_domain)
        {
            continue;
        }

        const NeighborEdgeKey edge_key = read_neighbor_edge_message(all_requests, offset);
        auto it = shareable_edges_by_neighbor.find(src_domain);
        if(it != shareable_edges_by_neighbor.end() &&
           it->second.find(edge_key) != it->second.end())
        {
            // Confirm: we have the same edge as src_domain.
            append_neighbor_edge_message(local_domain, src_domain, edge_key, responses);
        }
    }

    const std::vector<index_t> all_responses = allgather_index_vector(responses, comm);
    if((all_responses.size() % tuple_size) != 0u)
    {
        CONDUIT_ERROR("MPI generate_boundary gathered malformed edge responses.");
    }

    // Collect edges that were mutually confirmed.
    std::set<MatchedEdge> matched_edges;
    for(std::size_t offset = 0; offset < all_responses.size(); offset += tuple_size)
    {
        const index_t src_domain = all_responses[offset];
        if(all_responses[offset + 1] == local_domain)
        {
            matched_edges.insert(std::make_pair(src_domain,
                                                read_neighbor_edge_message(all_responses, offset)));
        }
    }

    return matched_edges;
}

// Select the 2D edges to emit as the boundary: locally singly-used edges
// whose candidate neighbor matches were not confirmed to be shared with
// a neighbor domain.
std::vector<LocalEdge>
select_boundary_edges(const std::map<LocalEdge, index_t> &edge_count,
                      const EdgeSharingInfo &sharing_info,
                      const std::set<MatchedEdge> &matched_edges)
{
    std::vector<LocalEdge> boundary_edges;
    for(const auto &entry : edge_count)
    {
        // Skip interior edges (count >= 2). Only edges used by exactly one
        // local element can be part of a boundary.
        if(entry.second != 1)
        {
            continue;
        }

        // Check if this edge was confirmed as shared with a neighbor via
        // the MPI handshake. If confirmed, it's an inter-domain boundary,
        // not a physical boundary.
        auto shared_it = sharing_info.candidate_shared_edges.find(entry.first);
        bool matched = false;
        if(shared_it != sharing_info.candidate_shared_edges.end())
        {
            for(const auto &candidate : shared_it->second)
            {
                if(matched_edges.find(candidate) != matched_edges.end())
                {
                    matched = true;
                    break;
                }
            }
        }
        // Edge with count == 1 that was NOT matched with
        // a neighbor = physical boundary.
        if(!matched)
        {
            boundary_edges.push_back(entry.first);
        }
    }

    return boundary_edges;
}

// Emit a Mesh Blueprint line topology for selected 2D boundary edges, using
// the integer dtype selected from the source topology.
void
emit_2d_boundary_topology(const std::vector<LocalEdge> &boundary_edges,
                          const std::string &coordset_name,
                          const DataType &int_dtype,
                          conduit::Node &boundary_topo)
{
    if(boundary_edges.empty())
    {
        return;
    }

    initialize_boundary_topology(boundary_topo, coordset_name, "line");

    std::vector<index_t> boundary_conn(boundary_edges.size() * 2u);
    for(std::size_t i = 0; i < boundary_edges.size(); ++i)
    {
        boundary_conn[2u * i] = boundary_edges[i].first;
        boundary_conn[2u * i + 1u] = boundary_edges[i].second;
    }

    conduit::Node temp;
    temp.set(boundary_conn);
    temp.to_data_type(int_dtype.id(), boundary_topo["elements/connectivity"]);
}

// Count orientation-independent polyhedral faces by their sorted vertex ids.
// Faces with count one are potential physical boundaries; face_to_subelem_id
// records the source subelement id needed to copy their original connectivity.
FaceCountInfo
count_local_faces(const conduit::Node &elements,
                  const conduit::Node &subelements)
{
    const auto conn_acc = elements.fetch_existing("connectivity").as_index_t_accessor();
    const auto size_acc = elements.fetch_existing("sizes").as_index_t_accessor();
    const auto offset_acc = elements.fetch_existing("offsets").as_index_t_accessor();
    const auto subconn_acc = subelements.fetch_existing("connectivity").as_index_t_accessor();
    const auto subsize_acc = subelements.fetch_existing("sizes").as_index_t_accessor();
    const auto suboffset_acc = subelements.fetch_existing("offsets").as_index_t_accessor();

    const index_t num_elems = size_acc.number_of_elements();
    FaceCountInfo info;
    for(index_t ei = 0; ei < num_elems; ++ei)
    {
        const index_t elem_size = size_acc[ei];
        const index_t elem_offset = offset_acc[ei];
        for(index_t fi = 0; fi < elem_size; ++fi)
        {
            const index_t subelem_id = conn_acc[elem_offset + fi];
            const index_t face_size = subsize_acc[subelem_id];
            const index_t face_offset = suboffset_acc[subelem_id];

            LocalFace sorted_face(static_cast<std::size_t>(face_size));
            for(index_t vi = 0; vi < face_size; ++vi)
            {
                sorted_face[static_cast<std::size_t>(vi)] = subconn_acc[face_offset + vi];
            }
            std::sort(sorted_face.begin(), sorted_face.end());

            info.face_count[sorted_face]++;
            info.face_to_subelem_id[sorted_face] = subelem_id;
        }
    }

    return info;
}

// For each locally singly-used face, use vertex adjset information to find
// neighbor domains that contain every face vertex and encode the face in that
// neighbor's adjset-value coordinates.
FaceSharingInfo
find_candidate_shared_faces(const std::map<LocalFace, index_t> &face_count,
                            const PairwiseVertexAdjInfo &pairwise_adj_info)
{
    FaceSharingInfo info;
    for(const auto &entry : face_count)
    {
        // Only process faces used by exactly one local element. Faces with
        // count >= 2 are interior (shared by multiple local elements), so
        // they cannot be domain boundaries. Faces with count == 1 are 
        // candidates for either physical boundaries or inter-domain
        // boundaries.
        if(entry.second != 1)
        {
            continue;
        }

        // Find neighbor domains that share all vertices of this face.
        const std::set<index_t> common_neighbors =
            intersect_neighbors_for_vertices(pairwise_adj_info, entry.first);
        for(const index_t nbr : common_neighbors)
        {
            auto pos_map_it = pairwise_adj_info.neighbor_vertex_pos.find(nbr);
            if(pos_map_it == pairwise_adj_info.neighbor_vertex_pos.end())
            {
                continue;
            }

            NeighborFaceKey face_key;
            face_key.reserve(entry.first.size());
            bool missing_pos = false;
            for(const index_t v : entry.first)
            {
                const auto p_it = pos_map_it->second.find(v);
                if(p_it == pos_map_it->second.end())
                {
                    missing_pos = true;
                    break;
                }
                face_key.push_back(p_it->second);
            }
            if(missing_pos)
            {
                continue;
            }

            std::sort(face_key.begin(), face_key.end());
            info.candidate_shared_faces[entry.first].insert(std::make_pair(nbr, face_key));
            info.shareable_faces_by_neighbor[nbr].insert(face_key);
        }
    }

    return info;
}

// Confirm 3D shared-face candidates with a two-phase all-rank MPI handshake.
// Face records are variable length, but the acceptance rule mirrors edge
// matching: both domains must advertise the same neighbor-local key.
std::set<MatchedFace>
exchange_matched_faces(index_t local_domain,
                       const std::map<index_t, std::set<NeighborFaceKey>> &shareable_faces_by_neighbor,
                       MPI_Comm comm)
{
    // Phase 1: Broadcast candidate faces to all ranks.
    // Each rank sends: "I have face X that might be shared with domain Y."
    std::vector<index_t> requests;
    for(const auto &entry : shareable_faces_by_neighbor)
    {
        for(const auto &face_key : entry.second)
        {
            append_neighbor_face_message(local_domain, entry.first, face_key, requests);
        }
    }
    const std::vector<index_t> all_requests = allgather_index_vector(requests, comm);

    // Phase 2: Process requests and send responses.
    // Only respond if we have the same face as a boundary candidate.
    // This ensures both domains agree the face is shared.
    std::vector<index_t> responses;
    for(std::size_t offset = 0; offset < all_requests.size();)
    {
        std::size_t next_offset = offset;
        const index_t src_domain = all_requests[offset];
        const index_t dst_domain = all_requests[offset + 1];
        const NeighborFaceKey face_key =
            read_neighbor_face_message(all_requests, offset, &next_offset);
        offset = next_offset;
        if(dst_domain != local_domain)
        {
            continue;
        }

        auto it = shareable_faces_by_neighbor.find(src_domain);
        if(it != shareable_faces_by_neighbor.end() &&
           it->second.find(face_key) != it->second.end())
        {
            // Confirm: we have the same face pointing back at src_domain.
            append_neighbor_face_message(local_domain, src_domain, face_key, responses);
        }
    }

    const std::vector<index_t> all_responses = allgather_index_vector(responses, comm);
    // Collect faces that were mutually confirmed.
    std::set<MatchedFace> matched_faces;
    for(std::size_t offset = 0; offset < all_responses.size();)
    {
        std::size_t next_offset = offset;
        const index_t src_domain = all_responses[offset];
        const index_t dst_domain = all_responses[offset + 1];
        const NeighborFaceKey face_key =
            read_neighbor_face_message(all_responses, offset, &next_offset);
        offset = next_offset;
        if(dst_domain == local_domain)
        {
            matched_faces.insert(std::make_pair(src_domain, face_key));
        }
    }

    return matched_faces;
}

// Select the 3D face subelement ids to emit as the boundary: locally
// singly-used faces who were not confirmed to be shared with a neighbor.
std::vector<index_t>
select_boundary_face_ids(const FaceCountInfo &face_info,
                         const FaceSharingInfo &sharing_info,
                         const std::set<MatchedFace> &matched_faces)
{
    std::vector<index_t> boundary_face_ids;
    for(const auto &entry : face_info.face_count)
    {
        // Skip interior faces (count >= 2). Only faces used by exactly one
        // local element can be part of a boundary.
        if(entry.second != 1)
        {
            continue;
        }

        // Check if this face was confirmed as shared with a neighbor via
        // the MPI handshake. If confirmed, it's an inter-domain boundary,
        // not a physical boundary.
        auto shared_it = sharing_info.candidate_shared_faces.find(entry.first);
        bool matched = false;
        if(shared_it != sharing_info.candidate_shared_faces.end())
        {
            for(const auto &candidate : shared_it->second)
            {
                if(matched_faces.find(candidate) != matched_faces.end())
                {
                    matched = true;
                    break;
                }
            }
        }
        // Face with count == 1 that was NOT matched with
        // a neighbor = physical boundary.
        if(!matched)
        {
            boundary_face_ids.push_back(face_info.face_to_subelem_id.at(entry.first));
        }
    }

    return boundary_face_ids;
}

// Emit a Mesh Blueprint polygonal topology for selected 3D boundary faces,
// copying each chosen subelement's original vertex order and sizes.
void
emit_3d_boundary_topology(const std::vector<index_t> &boundary_face_ids,
                          const conduit::Node &subelements,
                          const std::string &coordset_name,
                          const DataType &int_dtype,
                          conduit::Node &boundary_topo)
{
    if(boundary_face_ids.empty())
    {
        return;
    }

    const auto subconn_acc = subelements.fetch_existing("connectivity").as_index_t_accessor();
    const auto subsize_acc = subelements.fetch_existing("sizes").as_index_t_accessor();
    const auto suboffset_acc = subelements.fetch_existing("offsets").as_index_t_accessor();

    initialize_boundary_topology(boundary_topo, coordset_name, "polygonal");

    index_t total_boundary_verts = 0;
    for(const index_t subelem_id : boundary_face_ids)
    {
        total_boundary_verts += subsize_acc[subelem_id];
    }

    std::vector<index_t> boundary_conn(static_cast<std::size_t>(total_boundary_verts));
    std::vector<index_t> boundary_sizes(boundary_face_ids.size());
    std::vector<index_t> boundary_offsets(boundary_face_ids.size());
    index_t current_offset = 0;
    for(std::size_t i = 0; i < boundary_face_ids.size(); ++i)
    {
        const index_t subelem_id = boundary_face_ids[i];
        const index_t face_size = subsize_acc[subelem_id];
        const index_t face_offset = suboffset_acc[subelem_id];
        boundary_sizes[i] = face_size;
        boundary_offsets[i] = current_offset;
        for(index_t vi = 0; vi < face_size; ++vi)
        {
            boundary_conn[static_cast<std::size_t>(current_offset + vi)] =
                subconn_acc[face_offset + vi];
        }
        current_offset += face_size;
    }

    conduit::Node temp;
    temp.set(boundary_conn);
    temp.to_data_type(int_dtype.id(), boundary_topo["elements/connectivity"]);
    temp.set(boundary_sizes);
    temp.to_data_type(int_dtype.id(), boundary_topo["elements/sizes"]);
    temp.set(boundary_offsets);
    temp.to_data_type(int_dtype.id(), boundary_topo["elements/offsets"]);
}

//-------------------------------------------------------------------------
// Per fine-neighbor face data produced by match_nbr_elems. to_polytopal later
// uses it to replace one coarse boundary face with the matching fine faces.
struct SharedFace
{
    index_t m_face_id;
    std::vector<index_t> m_fine_subelem;
};


// Coarse/fine boundary bookkeeping for one coarse domain touching one finer
// neighbor domain. The adjset-window scan initializes the coarse side and
// coarse elements; match_nbr_elems fills the fine neighbor element and face maps
// consumed when to_polytopal subdivides the coarse boundary face.
struct PolyBndry
{
    index_t side; //which coarse/reference 3D side, 0-5
    index_t m_nbr_rank;
    index_t m_nbr_id;
    size_t m_nbrs_per_face; //fine faces expected to cover a full coarse face
    std::vector<index_t> m_elems; //coarse elems that touch this boundary side
    std::map<index_t, index_t> m_bface; //map from coarse elem to coarse face id
    std::map<index_t, std::vector<index_t> > m_nbr_elems; //map from coarse
                                                          //elem to all fine
                                                          //nbr elems that
                                                          //touch it
    //outer map: local elem, inner map: nbr elem to face
    std::map<index_t, std::map<index_t, SharedFace> > m_nbr_faces;
};

} // end namespace detail

//-----------------------------------------------------------------------------
// blueprint::mesh::index protocol interface
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
bool
verify(const conduit::Node &n,
       conduit::Node &info,
       MPI_Comm comm)
{
    int par_size = relay::mpi::size(comm);

    // NOTE(JRC): MPI tasks without any domains should use a multi-domain
    // format with empty contents (i.e. an empty object or list node).
    int local_verify_ok = conduit::blueprint::mesh::verify(n, info) ? 1 : 0;
    int global_verify_ok = 0;

    Node n_snd, n_reduce;
    // make sure some MPI task actually had bp data
    n_snd.set_external(&local_verify_ok,1);
    n_reduce.set_external(&global_verify_ok,1);

    relay::mpi::sum_all_reduce(n_snd, n_reduce, comm);
    return global_verify_ok == par_size;
}

//-------------------------------------------------------------------------
void
generate_boundary(conduit::Node &mesh,
                  const std::string &topo_name,
                  const std::string &boundary_topo_name,
                  MPI_Comm comm)
{
    const std::string boundary_topo_path("topologies/" + boundary_topo_name);

    auto install_boundary_topology = [&mesh, &boundary_topo_path](const conduit::Node &boundary_topo)
    {
        if(boundary_topo.dtype().is_empty())
        {
            if(mesh.has_path(boundary_topo_path))
            {
                mesh.remove(boundary_topo_path);
            }
        }
        else
        {
            mesh[boundary_topo_path].set(boundary_topo);
        }
    };

    // Check if mesh is completely empty (no state, no coordsets, no topologies)
    // This is valid for ranks with no local domains - they still participate in collectives
    const bool mesh_is_empty = mesh.dtype().is_empty();

    const std::string topo_path("topologies/" + topo_name);

    // Determine topology dimension via MPI collective
    // Ranks with mesh data will have valid dim, empty ranks will have dim=-1
    int local_dim = -1;
    if(!mesh_is_empty)
    {
        if(mesh.has_path(topo_path))
        {
            const conduit::Node &topo = mesh.fetch_existing(topo_path);
            const conduit::blueprint::mesh::utils::ShapeType topo_shape(topo);
            local_dim = topo_shape.dim;
        }
    }

    // Gather dimension from all ranks to determine if 2D or 3D
    int global_dim = -1;
    MPI_Allreduce(&local_dim, &global_dim, 1, MPI_INT, MPI_MAX, comm);

    if(mesh_is_empty)
    {
        // Participate in the same MPI collectives that ranks with data will call
        // The dimension determines whether to call edges (2D) or faces (3D)
        if(global_dim == 2)
        {
            std::map<index_t, std::set<detail::NeighborEdgeKey>> empty_edges_map;
            detail::exchange_matched_edges(0, empty_edges_map, comm);
        }
        else if(global_dim == 3)
        {
            std::map<index_t, std::set<detail::NeighborFaceKey>> empty_faces_map;
            detail::exchange_matched_faces(0, empty_faces_map, comm);
        }
        // If global_dim is still -1, no rank has data, so no collectives to participate in
        conduit::Node boundary_topo;
        install_boundary_topology(boundary_topo);
        return;
    }

    if(!mesh.has_path(topo_path))
    {
        CONDUIT_ERROR("generate_boundary requires topology " << topo_name << " in the input mesh.");
    }

    const conduit::Node &topo = mesh.fetch_existing(topo_path);
    const conduit::blueprint::mesh::utils::ShapeType topo_shape(topo);
    if(topo_shape.dim < 2 || topo_shape.dim > 3)
    {
        CONDUIT_ERROR("MPI generate_boundary requires a 2D or 3D topology.");
    }

    if(!mesh.has_path("state/domain_id"))
    {
        CONDUIT_ERROR("MPI generate_boundary requires state/domain_id on the local domain.");
    }
    const index_t local_domain = mesh.fetch_existing("state/domain_id").to_index_t();

    const auto pairwise_adj_info =
        detail::build_pairwise_vertex_adj_info(mesh, topo_name);
    const DataType int_dtype = bputils::find_widest_dtype(topo, bputils::DEFAULT_INT_DTYPES);
    const std::string coordset_name = topo.fetch_existing("coordset").as_string();

    if(topo_shape.dim == 2)
    {
        const conduit::Node &elements = topo.fetch_existing("elements");
        const auto edge_count = detail::count_local_edges(elements);
        const auto sharing_info =
            detail::find_candidate_shared_edges(edge_count, pairwise_adj_info);
        const auto matched_edges =
            detail::exchange_matched_edges(local_domain, sharing_info.shareable_edges_by_neighbor, comm);
        const auto boundary_edges =
            detail::select_boundary_edges(edge_count, sharing_info, matched_edges);

        // If no local physical boundary edges are found, leave boundary_topo empty.
        conduit::Node boundary_topo;
        detail::emit_2d_boundary_topology(boundary_edges, coordset_name, int_dtype, boundary_topo);
        install_boundary_topology(boundary_topo);
        return;
    }

    const conduit::Node &elements = topo.fetch_existing("elements");
    if(!topo.has_path("subelements"))
    {
        CONDUIT_ERROR("MPI generate_boundary requires subelements for 3D polyhedral topology.");
    }

    const conduit::Node &subelements = topo.fetch_existing("subelements");
    const auto face_info = detail::count_local_faces(elements, subelements);
    const auto sharing_info =
        detail::find_candidate_shared_faces(face_info.face_count, pairwise_adj_info);
    const auto matched_faces =
        detail::exchange_matched_faces(local_domain, sharing_info.shareable_faces_by_neighbor, comm);
    const std::vector<index_t> boundary_face_ids =
        detail::select_boundary_face_ids(face_info, sharing_info, matched_faces);

    // If no local physical boundary faces are found, leave boundary_topo empty.
    conduit::Node boundary_topo;
    detail::emit_3d_boundary_topology(boundary_face_ids,
                                      subelements,
                                      coordset_name,
                                      int_dtype,
                                      boundary_topo);
    install_boundary_topology(boundary_topo);
}

//-------------------------------------------------------------------------
void
generate_index(const conduit::Node &mesh,
               const std::string &ref_path,
               Node &index_out,
               MPI_Comm comm)
{
    // we need a list of all possible topos, coordsets, etc
    // for the blueprint index in the root file. 
    //
    // across ranks, domains may be sparse
    //  for example: a topo may only exist in one domain
    // so we union all local mesh indices, and then 
    // se an all gather and union the results together
    // to create an accurate global index. 

    index_t local_num_domains = blueprint::mesh::number_of_domains(mesh);
    // note: 
    // find global # of domains w/o conduit_blueprint_mpi for now
    // since we aren't yet linking conduit_blueprint_mpi
    Node n_src, n_reduce;
    n_src = local_num_domains;

    relay::mpi::sum_all_reduce(n_src,
                               n_reduce,
                               comm);

    index_t global_num_domains = n_reduce.to_int();

    index_out.reset();

    Node local_idx, gather_idx;

    if(local_num_domains > 0)
    {
        ::conduit::blueprint::mesh::generate_index(mesh,
                                                   ref_path,
                                                   global_num_domains,
                                                   local_idx);
    }

    relay::mpi::all_gather_using_schema(local_idx,
                                        gather_idx,
                                        comm);

    // union all entries into final index that reps
    // all domains
    NodeConstIterator itr = gather_idx.children();
    while(itr.has_next())
    {
        const Node &curr = itr.next();
        index_out.update(curr);
    }
}


//-----------------------------------------------------------------------------
void generate_domain_to_rank_map(const conduit::Node &mesh,
                                 Node &domain_to_rank_map,
                                 MPI_Comm comm)
{
    int64 par_rank = relay::mpi::rank(comm);
    int64 max_local_id = -1;

    std::vector<const Node *> domains = ::conduit::blueprint::mesh::domains(mesh);
    std::vector<int64> local_domains;
    for(index_t di = 0; di < (index_t)domains.size(); di++)
    {
        const conduit::Node &domain = *domains[di];

        int64 domain_id = par_rank;
        if(domain.has_child("state") && domain["state"].has_child("domain_id"))
        {
            domain_id = domain["state/domain_id"].to_int64();
        }
        local_domains.push_back(domain_id);

        max_local_id = (domain_id > max_local_id) ? domain_id : max_local_id;
    }

    Node max_local, max_global;
    max_local.set_int64(max_local_id);
    max_global.set_int64(-1);
    relay::mpi::max_all_reduce(max_local, max_global, comm);

    std::vector<int64> local_map(max_global.as_int64() + 1, -1);
    for(auto m_itr = local_domains.begin(); m_itr != local_domains.end(); ++m_itr)
    {
        local_map[*m_itr] = par_rank;
    }

    Node local_par;
    local_par.set_external(&local_map[0], local_map.size());

    relay::mpi::max_all_reduce(local_par, domain_to_rank_map, comm);
}


//-----------------------------------------------------------------------------
index_t
number_of_domains(const conduit::Node &n,
                  MPI_Comm comm)
{
    // called only when mesh bp very is true, simplifies logic here
    index_t local_num_domains = 0;
    if(!n.dtype().is_empty())
    {
        local_num_domains = ::conduit::blueprint::mesh::number_of_domains(n);
    }

    index_t global_num_domains = 0;

    Node n_snd, n_reduce;
    // count all domains with mpi
    n_snd.set_external(&local_num_domains,1);
    n_reduce.set_external(&global_num_domains,1);

    relay::mpi::all_reduce(n_snd, n_reduce, MPI_SUM, comm);
    return global_num_domains;
}

//-----------------------------------------------------------------------------
void
state(const conduit::Node &mesh,
      conduit::Node &state,
      MPI_Comm comm)
{
    state.reset();
    ::conduit::blueprint::mesh::state(mesh, state);

    int local = std::numeric_limits<int>::max();
    const int par_rank = relay::mpi::rank(comm);
    if (state.number_of_children() > 0)
    {
        local = par_rank;
    }

    Node n_local, n_reduced;
    n_local = local;
    relay::mpi::min_all_reduce(n_local,
                               n_reduced,
                               comm);

    int global = n_reduced.as_int();
    if (global == std::numeric_limits<int>::max())
    {
        // no state
        return;
    }

    // min rank that has state
    relay::mpi::broadcast_using_schema(state, global, comm);
}

//-------------------------------------------------------------------------
index_t
cycle(const conduit::Node &mesh, MPI_Comm comm)
{
    Node state;
    ::conduit::blueprint::mpi::mesh::state(mesh, state, comm);
    if (state.has_child("cycle"))
    {
        return state["cycle"].to_index_t();
    }
    return std::numeric_limits<int>::max();
}

//-------------------------------------------------------------------------
float64
time(const conduit::Node &mesh, MPI_Comm comm)
{
    Node state;
    ::conduit::blueprint::mpi::mesh::state(mesh, state, comm);
    if (state.has_child("time"))
    {
        return state["time"].to_float64();
    }
    return std::numeric_limits<int>::max();
}

//-------------------------------------------------------------------------
// Helper function for trivial case where a mesh is passed into
// Partitioner::combine with a single domain.  Sets original_vertex_ids
// field as 1-1 mapping of the vertex ids of the single domain.
static void
set_single_domain_original_vertex_ids(Node &mesh,
                                      const std::string &topo_name)
{
    std::vector<Node*> domains = conduit::blueprint::mesh::domains(mesh);
    if(domains.size() != 1)
    {
        return;
    }

    Node &dom = *domains.front();
    if(dom.has_path("fields/original_vertex_ids"))
    {
        return;
    }

    std::string coordset_name = "coords";
    if(dom.has_path("topologies") && dom["topologies"].number_of_children() > 0)
    {
        const Node &topo = dom["topologies"][0];
        if(topo.has_child("coordset"))
        {
            coordset_name = topo["coordset"].as_string();
        }
    }

    if(!dom.has_path("coordsets/" + coordset_name))
    {
        return;
    }

    const index_t nverts =
        conduit::blueprint::mesh::coordset::length(dom["coordsets"][coordset_name]);
    const index_t orig_domain_id =
        dom.has_path("state/domain_id")
            ? dom["state/domain_id"].to_index_t()
            : 0;

    std::vector<index_t> orig_domains(static_cast<std::size_t>(nverts),
                                      orig_domain_id);
    std::vector<index_t> orig_ids(static_cast<std::size_t>(nverts));
    for(index_t i = 0; i < nverts; ++i)
    {
        orig_ids[static_cast<std::size_t>(i)] = i;
    }

    Node &out_field = dom["fields/original_vertex_ids"];
    out_field["topology"].set(topo_name);
    out_field["association"].set("vertex");
    out_field["values/domains"].set(orig_domains);
    out_field["values/ids"].set(orig_ids);
}

//-------------------------------------------------------------------------
// Helper function for trivial case where a mesh is passed into
// Partitioner::combine with a single domain.  Sets original_element_ids
// field as 1-1 mapping of the element ids of the single domain.
static void
set_single_domain_original_element_ids(Node &mesh,
                                       const std::string &topo_name)
{
    std::vector<Node*> domains = conduit::blueprint::mesh::domains(mesh);
    if(domains.size() != 1)
    {
        return;
    }

    Node &dom = *domains.front();
    if(dom.has_path("fields/original_element_ids"))
    {
        return;
    }

    const std::string topo_path = "topologies/" + topo_name;
    if(!dom.has_path(topo_path))
    {
        return;
    }

    const index_t nelems =
        conduit::blueprint::mesh::topology::length(dom["topologies"][topo_name]);
    const index_t orig_domain_id =
        dom.has_path("state/domain_id")
            ? dom["state/domain_id"].to_index_t()
            : 0;

    std::vector<index_t> orig_domains(static_cast<std::size_t>(nelems),
                                      orig_domain_id);
    std::vector<index_t> orig_ids(static_cast<std::size_t>(nelems));
    for(index_t i = 0; i < nelems; ++i)
    {
        orig_ids[static_cast<std::size_t>(i)] = i;
    }

    Node &out_field = dom["fields/original_element_ids"];
    out_field["topology"].set(topo_name);
    out_field["association"].set("element");
    out_field["values/domains"].set(orig_domains);
    out_field["values/ids"].set(orig_ids);
}

//-------------------------------------------------------------------------
void to_polytopal(const Node &n,
                  Node &dest,
                  const std::string& name,
                  MPI_Comm comm)
{
    const std::vector<const conduit::Node *> doms = ::conduit::blueprint::mesh::domains(n);

    // make sure all topos match
    index_t ok = 1;
    index_t num_doms = (index_t) doms.size();
    index_t dims = -1;

    for (const auto& dom_ptr : doms)
    {
        if(dom_ptr->fetch("topologies").has_child(name))
        {
            const Node &topo = dom_ptr->fetch("topologies")[name];
            if(topo["type"].as_string() == "structured")
            {
                dims = topo["elements/dims"].number_of_children();
            }
            else
            {
                ok = 0;
            }
        }else
        {
            ok = 0;
        }
    }
    
    // reduce and check for consistency (all ok, and all doms are either 2d or 3d)
    Node local, gather;
    local.set(DataType::index_t(3));
    index_t_array local_vals = local.value();
    local_vals[0] = ok;
    local_vals[1] = num_doms;
    local_vals[2] = dims;

    // Note: this might be more efficient as
    // a set of flat gathers into separate arrays
    relay::mpi::all_gather_using_schema(local,
                                        gather,
                                        comm);

    NodeConstIterator gitr =  gather.children();
    index_t gather_dims = -1;
    while(gitr.has_next() && (ok == 1))
    {
        const Node &curr = gitr.next();
        index_t_array gather_vals = curr.value();
        if(gather_vals[0] != 1)
        {
            ok = 0;
        }
        else
        {
            // this proc has domains and we haven't inited dims
            if( gather_vals[1] > 0 && gather_dims == -1)
            {
                gather_dims = gather_vals[2];
            }
            else if(gather_vals[1] > 0) // this proc has domains
            {
                if(gather_dims != gather_vals[2])
                {
                    ok = 0;
                }
            }
        }
    }

    if(ok == 1)
    {
        if(gather_dims == 2)
        {
            to_polygonal(n,dest,name,comm);
        }
        else if(gather_dims == 3)
        {
            to_polyhedral(n,dest,name,comm);
        }
        else
        {
            CONDUIT_ERROR("to_polytopal only supports 2d or 3d structured toplogies"
                          " (passed mesh has dims = " << gather_dims  << ")");
        }
    }
    else
    {
        CONDUIT_ERROR("to_polytopal only supports structured toplogies");
    }

    // Use conduit::blueprint::mesh::Partitioner::combine to combine
    // polytopal domains into a single domain per rank.

    std::vector<Node*> domains =
        conduit::blueprint::mesh::domains(dest);
    set_single_domain_original_vertex_ids(dest, name);
    set_single_domain_original_element_ids(dest, name);
    domains = conduit::blueprint::mesh::domains(dest);

    // Get MPI rank to use as domain_id for the combined domain
    int par_rank = 0;
    MPI_Comm_rank(comm, &par_rank);

    // Only combine if there are domains to combine
    // Ranks with no local domains will have an empty domains vector
    if(!domains.empty())
    {
        std::vector<const Node*> mesh_ptrs;
        mesh_ptrs.reserve(domains.size());
        for(Node *dom : domains)
        {
            mesh_ptrs.push_back(dom);
        }
        std::vector<index_t> chunk_ids(mesh_ptrs.size());
        for(index_t i = 0; i < static_cast<index_t>(mesh_ptrs.size()); ++i)
        {
            chunk_ids[i] = i;
        }
        Node output_mesh;

        conduit::blueprint::mesh::Partitioner partitioner;

        // Use MPI rank as domain_id to ensure each rank has unique domain_id.
        // This is required for normalize_adjset_groups to generate correct
        // canonical group names.
        partitioner.combine(par_rank, mesh_ptrs, chunk_ids, output_mesh);
        dest.move(output_mesh);
    }
    // else: dest remains empty for ranks with no local domains

    // Normalize adjset groups to ensure consistent format:
    // - Merge duplicate groups with same neighbors
    // - Sort boundary values spatially
    // - Use canonical group names
    if(!dest.dtype().is_empty())
    {
        detail::normalize_adjset_groups(dest);
    }
}

//-------------------------------------------------------------------------
// The coordset that a domain's topology references, or nullptr if none.
static const Node *
topo_coordset(const Node &dom, const std::string &topo_name)
{
    const std::string path = "topologies/" + topo_name;
    return dom.has_path(path) ?
        bputils::find_reference_node(dom[path], "coordset") : nullptr;
}

//-------------------------------------------------------------------------
// Vertex count of a domain's topology, or -1 if it has none.
static index_t
topo_vertex_count(const Node &dom, const std::string &topo_name)
{
    const Node *cset = topo_coordset(dom, topo_name);
    return cset ? bputils::coordset::length(*cset) : index_t(-1);
}

//-------------------------------------------------------------------------
PolytopalVertexTransfer::PolytopalVertexTransfer(const Node &orig_mesh,
                                                 const Node &poly_mesh,
                                                 MPI_Comm comm)
    : mpi_comm(comm), poly_nverts(-1)
{
    const int par_size = relay::mpi::size(comm);
    const MPI_Datatype mpi_index_t =
        conduit::relay::mpi::conduit_dtype_to_mpi_dtype(DataType::index_t(1));

    const std::string source_map = "polytopal_source_vertex_ids";

    // Nothing may throw before the first reduction, or the other ranks
    // would be left waiting in a collective. Problems found locally only
    // set ok, and every rank raises the error together.
    int ok = 1;
    std::string msg;
    const auto fail = [&ok, &msg] (const std::string &m)
    {
        if(ok) { msg = m; }
        ok = 0;
    };

    // The source map of this rank's polytopal domain
    const std::vector<const Node *> poly_doms =
        ::conduit::blueprint::mesh::domains(poly_mesh);
    const Node *src_fld = nullptr;
    if(poly_doms.size() > 1)
    {
        fail("poly_mesh has more than one domain on this rank.");
    }
    else if(poly_doms.size() == 1)
    {
        const Node &pdom = *poly_doms[0];
        if(!pdom.has_path("fields/" + source_map) ||
           !pdom.has_path("fields/" + source_map + "/values/domains") ||
           !pdom.has_path("fields/" + source_map + "/values/ids") ||
           !pdom.has_path("fields/" + source_map + "/values/ranks"))
        {
            fail("poly_mesh has no complete source map field '" +
                 source_map + "'.");
        }
        else
        {
            src_fld = &pdom["fields/" + source_map];
            const Node *topo = bputils::find_reference_node(*src_fld, "topology");
            const Node *cset = topo ?
                bputils::find_reference_node(*topo, "coordset") : nullptr;
            if(cset)
            {
                topo_name = (*src_fld)["topology"].as_string();
                poly_nverts = bputils::coordset::length(*cset);
            }
            else
            {
                fail("source map field '" + source_map +
                     "' has no valid topology and coordset.");
            }
        }
    }

    // Group the polytopal vertices by the rank that owns their source
    std::vector<std::vector<index_t> > dest_by_rank(par_size);
    std::vector<std::vector<index_t> > req_by_rank(par_size);
    if(ok && src_fld)
    {
        const index_t_accessor doms =
            (*src_fld)["values/domains"].as_index_t_accessor();
        const index_t_accessor ids =
            (*src_fld)["values/ids"].as_index_t_accessor();
        const index_t_accessor ranks =
            (*src_fld)["values/ranks"].as_index_t_accessor();
        if(doms.number_of_elements() != poly_nverts ||
           ids.number_of_elements() != poly_nverts ||
           ranks.number_of_elements() != poly_nverts)
        {
            fail("source map length does not match the polytopal vertex count.");
        }
        for(index_t v = 0; ok && v < poly_nverts; v++)
        {
            if(doms[v] < 0 || ids[v] < 0 || ranks[v] < 0 || ranks[v] >= par_size)
            {
                fail("polytopal vertex has no valid source in the source map.");
            }
            else
            {
                dest_by_rank[ranks[v]].push_back(v);
                req_by_rank[ranks[v]].push_back(doms[v]);
                req_by_rank[ranks[v]].push_back(ids[v]);
            }
        }
    }

    const int par_rank = relay::mpi::rank(comm);

    // Domain ids and vertex counts of the original mesh, for lookups now and
    // for detecting a stale plan later. to_polytopal makes a polytopal domain
    // on every rank that has original domains, so one without is an error.
    const std::vector<const Node *> orig_doms =
        ::conduit::blueprint::mesh::domains(orig_mesh);
    if(!orig_doms.empty() && poly_doms.empty())
    {
        fail("this rank has orig_mesh domains but no poly_mesh domain.");
    }
    for(size_t d = 0; ok && d < orig_doms.size(); d++)
    {
        const Node *odom = orig_doms[d];
        const index_t nverts = topo_vertex_count(*odom, topo_name);
        if(topo_name.empty() || nverts < 0 ||
           !odom->has_path("state/domain_id"))
        {
            fail("orig_mesh domain has no state/domain_id or topology '" +
                 topo_name + "' with a coordset.");
            break;
        }
        orig_info.push_back((*odom)["state/domain_id"].to_index_t());
        orig_info.push_back(nverts);
    }

    int global_ok = 1;
    MPI_Allreduce(&ok, &global_ok, 1, MPI_INT, MPI_MIN, comm);
    if(!global_ok)
    {
        CONDUIT_ERROR("PolytopalVertexTransfer: " <<
                      (msg.empty() ? "an error was found on another rank." : msg));
    }

    // Tag for constructor's nonblocking communication
    const int VTRANSFER_CTOR_TAG = 228100;
    const int ctor_tag = conduit::relay::mpi::safe_tag(VTRANSFER_CTOR_TAG, comm);

    // Tell each rank which vertices we need from it
    req_counts.assign(par_size, 0);
    send_counts.assign(par_size, 0);
    std::vector<index_t> send_buf;
    for(int r = 0; r < par_size; r++)
    {
        req_counts[r] = static_cast<int>(dest_by_rank[r].size());
        dest_vertices.insert(dest_vertices.end(),
                             dest_by_rank[r].begin(), dest_by_rank[r].end());
        send_buf.insert(send_buf.end(),
                        req_by_rank[r].begin(), req_by_rank[r].end());
    }
    MPI_Alltoall(req_counts.data(), 1, MPI_INT,
                 send_counts.data(), 1, MPI_INT, comm);

    // Each request is a (domain id, vertex id) pair
    std::vector<int> send_cnt(par_size), send_dsp(par_size);
    std::vector<int> recv_cnt(par_size), recv_dsp(par_size);
    int send_total = 0, recv_total = 0;
    for(int r = 0; r < par_size; r++)
    {
        send_cnt[r] = 2 * req_counts[r];
        recv_cnt[r] = 2 * send_counts[r];
        send_dsp[r] = send_total;
        recv_dsp[r] = recv_total;
        send_total += send_cnt[r];
        recv_total += recv_cnt[r];
    }
    std::vector<index_t> recv_buf(recv_total);

    // Identify ranks with nonzero send/recv counts (excluding same rank)
    std::vector<int> recv_peers, send_peers;
    for(int r = 0; r < par_size; r++)
    {
        if(r != par_rank)
        {
            if(recv_cnt[r] > 0)
            {
                recv_peers.push_back(r);
            }
            if(send_cnt[r] > 0)
            {
                send_peers.push_back(r);
            }
        }
    }

    // Requests to this rank are copied instead of sent through MPI
    std::copy_n(send_buf.begin() + send_dsp[par_rank], send_cnt[par_rank],
                recv_buf.begin() + recv_dsp[par_rank]);

    // Post nonblocking sends and receives only to ranks with nonzero counts
    std::vector<MPI_Request> pending_reqs(recv_peers.size() + send_peers.size());
    int req_id = 0;

    // Post all receives first
    for(int r : recv_peers)
    {
        MPI_Irecv(recv_buf.data() + recv_dsp[r],
                  recv_cnt[r],
                  mpi_index_t,
                  r,
                  ctor_tag,
                  comm,
                  &pending_reqs[req_id]);
        req_id++;
    }

    // Then post all sends
    for(int r : send_peers)
    {
        MPI_Isend(send_buf.data() + send_dsp[r],
                  send_cnt[r],
                  mpi_index_t,
                  r,
                  ctor_tag,
                  comm,
                  &pending_reqs[req_id]);
        req_id++;
    }

    // Wait for all operations to complete
    if(!pending_reqs.empty())
    {
        MPI_Waitall(pending_reqs.size(), pending_reqs.data(), MPI_STATUSES_IGNORE);
    }

    // Resolve the requested domain ids to local original domains
    std::map<index_t, index_t> domain_id_to_orig_index;
    for(size_t i = 0; i < orig_info.size() / 2; i++)
    {
        domain_id_to_orig_index[orig_info[2*i]] = static_cast<index_t>(i);
    }
    ok = 1;
    msg.clear();
    for(size_t k = 0; ok && k < recv_buf.size() / 2; k++)
    {
        const auto itr = domain_id_to_orig_index.find(recv_buf[2*k]);
        if(itr == domain_id_to_orig_index.end() ||
           recv_buf[2*k+1] >= orig_info[2*itr->second+1])
        {
            fail("a requested source vertex is not in orig_mesh.");
        }
        else
        {
            send_domains.push_back(itr->second);
            send_ids.push_back(recv_buf[2*k+1]);
        }
    }
    MPI_Allreduce(&ok, &global_ok, 1, MPI_INT, MPI_MIN, comm);
    if(!global_ok)
    {
        CONDUIT_ERROR("PolytopalVertexTransfer: " <<
                      (msg.empty() ? "an error was found on another rank." : msg));
    }
}

//-------------------------------------------------------------------------
void
PolytopalVertexTransfer::execute(const Node &orig_mesh,
                                 const Node &options,
                                 Node &poly_mesh) const
{
    const int par_size = relay::mpi::size(mpi_comm);

    // Nothing may throw before the reduction below, so problems found
    // locally only set ok.
    int ok = 1;
    std::string msg;
    const auto fail = [&ok, &msg] (const std::string &m)
    {
        if(ok) { msg = m; }
        ok = 0;
    };

    // The plan is stale if either mesh no longer has the shape it had
    const std::vector<const Node *> odoms =
        ::conduit::blueprint::mesh::domains(orig_mesh);
    const std::vector<Node *> pdoms =
        ::conduit::blueprint::mesh::domains(poly_mesh);
    if(pdoms.size() != (poly_nverts < 0 ? 0u : 1u) ||
       (!pdoms.empty() &&
        topo_vertex_count(*pdoms[0], topo_name) != poly_nverts) ||
       odoms.size() * 2 != orig_info.size())
    {
        fail("the meshes no longer match the plan, rebuild the plan.");
    }
    for(size_t d = 0; ok && d < odoms.size(); d++)
    {
        if(!odoms[d]->has_path("state/domain_id") ||
           (*odoms[d])["state/domain_id"].to_index_t() != orig_info[2*d] ||
           topo_vertex_count(*odoms[d], topo_name) != orig_info[2*d+1])
        {
            fail("the meshes no longer match the plan, rebuild the plan.");
        }
    }

    std::vector<std::string> fields;
    if(options.has_child("fields"))
    {
        const Node &nfields = options["fields"];
        if(nfields.dtype().is_string())
        {
            fields.push_back(nfields.as_string());
        }
        for(index_t i = 0; i < nfields.number_of_children(); i++)
        {
            if(nfields.child(i).dtype().is_string())
            {
                fields.push_back(nfields.child(i).as_string());
            }
            else
            {
                fail("options/fields entries must be strings.");
            }
        }
    }
    // coordinates also moves the x and y arrays of the explicit coordset
    bool coords = false;
    if(options.has_child("coordinates"))
    {
        const Node &ncoords = options["coordinates"];
        coords = ncoords.dtype().is_string() ? ncoords.as_string() == "true" :
                 (ncoords.dtype().is_number() && ncoords.to_int64() != 0);
    }
    if(fields.empty() && !coords)
    {
        fail("options/fields lists no fields and coordinates is not set.");
    }
    const std::string axes[2] = {"x", "y"};
    const size_t nf = fields.size();
    const size_t values_per_vertex = nf + (coords ? 2 : 0); // fields, then the axes

    // Fields to send must be scalar vertex fields on the original domains
    // that the plan reads from, and coordinates must be explicit.
    std::vector<char> used(odoms.size(), 0);
    for(const index_t d : send_domains)
    {
        used[d] = 1;
    }
    std::vector<std::vector<float64_accessor> > acc(odoms.size());
    for(size_t d = 0; ok && d < odoms.size(); d++)
    {
        for(size_t f = 0; used[d] && ok && f < nf; f++)
        {
            const std::string path = "fields/" + fields[f];
            const Node *fld = odoms[d]->has_path(path) ?
                &(*odoms[d])[path] : nullptr;
            if(!fld || !fld->has_child("association") ||
               (*fld)["association"].as_string() != "vertex" ||
               !fld->has_child("values"))
            {
                fail("orig_mesh has no vertex field '" + fields[f] + "'.");
                break;
            }
            const Node &vals = (*fld)["values"];
            if(vals.number_of_children() > 0 || !vals.dtype().is_number() ||
               vals.dtype().number_of_elements() != orig_info[2*d+1])
            {
                fail("field '" + fields[f] +
                     "' must be a scalar vertex field.");
                break;
            }
            acc[d].push_back(vals.as_float64_accessor());
        }
        for(size_t a = 0; coords && used[d] && ok && a < 2; a++)
        {
            const Node *cset = topo_coordset(*odoms[d], topo_name);
            if(!cset || !cset->has_child("type") ||
               (*cset)["type"].as_string() != "explicit" ||
               !cset->has_path("values/" + axes[a]) ||
               !(*cset)["values"][axes[a]].dtype().is_number() ||
               (*cset)["values"][axes[a]].dtype().number_of_elements() !=
                   orig_info[2*d+1])
            {
                fail("coordinates needs an explicit coordset with x and y "
                     "arrays on every orig_mesh domain.");
                break;
            }
            acc[d].push_back((*cset)["values"][axes[a]].as_float64_accessor());
        }
    }

    // The polytopal coordset must have the arrays to write into
    const Node *pcset = pdoms.empty() ? nullptr :
        topo_coordset(*pdoms[0], topo_name);
    for(size_t a = 0; coords && ok && pcset && a < 2; a++)
    {
        if(!pcset->has_path("values/" + axes[a]) ||
           !(*pcset)["values"][axes[a]].dtype().is_number() ||
           (*pcset)["values"][axes[a]].dtype().number_of_elements() !=
               poly_nverts)
        {
            fail("poly_mesh coordset has no x and y arrays to write to.");
        }
    }

    // An existing field of that name on poly_mesh must be a vertex field
    for(size_t f = 0; ok && !pdoms.empty() && f < nf; f++)
    {
        const std::string path = "fields/" + fields[f];
        if(pdoms[0]->has_path(path) &&
           (!(*pdoms[0])[path].has_child("association") ||
            (*pdoms[0])[path]["association"].as_string() != "vertex"))
        {
            fail("poly_mesh field '" + fields[f] + "' is not a vertex field.");
        }
    }

    // All ranks must agree on ok and on the number of values per vertex
    int flags[3] = {ok, static_cast<int>(values_per_vertex), -static_cast<int>(values_per_vertex)};
    MPI_Allreduce(MPI_IN_PLACE, flags, 3, MPI_INT, MPI_MIN, mpi_comm);
    if(!flags[0] || flags[1] != -flags[2])
    {
        CONDUIT_ERROR("PolytopalVertexTransfer::execute: " <<
                      (!msg.empty() ? msg :
                       !flags[0] ? "an error was found on another rank." :
                       "options/fields or coordinates differ between ranks."));
    }

    // Tag for vertex field transfer nonblocking communication
    const int VTRANSFER_TAG = 228000;
    const int tag = conduit::relay::mpi::safe_tag(VTRANSFER_TAG, mpi_comm);

    // Send the requested values, values_per_vertex per request, in plan order
    std::vector<double> send_buf(send_ids.size() * values_per_vertex);
    for(size_t k = 0; k < send_ids.size(); k++)
    {
        for(size_t c = 0; c < values_per_vertex; c++)
        {
            send_buf[k*values_per_vertex + c] = acc[send_domains[k]][c][send_ids[k]];
        }
    }
    std::vector<int> send_cnt(par_size), send_dsp(par_size);
    std::vector<int> recv_cnt(par_size), recv_dsp(par_size);
    int send_total = 0, recv_total = 0;
    for(int r = 0; r < par_size; r++)
    {
        send_cnt[r] = static_cast<int>(values_per_vertex) * send_counts[r];
        recv_cnt[r] = static_cast<int>(values_per_vertex) * req_counts[r];
        send_dsp[r] = send_total;
        recv_dsp[r] = recv_total;
        send_total += send_cnt[r];
        recv_total += recv_cnt[r];
    }
    std::vector<double> recv_buf(recv_total);

    // Identify ranks with nonzero send/recv counts (excluding same rank)
    const int par_rank = relay::mpi::rank(mpi_comm);
    std::vector<int> recv_peers, send_peers;
    for(int r = 0; r < par_size; r++)
    {
        if(r != par_rank)
        {
            if(recv_cnt[r] > 0)
            {
                recv_peers.push_back(r);
            }
            if(send_cnt[r] > 0)
            {
                send_peers.push_back(r);
            }
        }
    }

    // Values for this rank are copied instead of sent through MPI
    std::copy_n(send_buf.begin() + send_dsp[par_rank], send_cnt[par_rank],
                recv_buf.begin() + recv_dsp[par_rank]);

    // Post nonblocking sends and receives only to ranks with nonzero counts
    std::vector<MPI_Request> pending_reqs(recv_peers.size() + send_peers.size());
    int req_id = 0;

    // Post all receives first
    for(int r : recv_peers)
    {
        MPI_Irecv(recv_buf.data() + recv_dsp[r],
                  recv_cnt[r],
                  MPI_DOUBLE,
                  r,
                  tag,
                  mpi_comm,
                  &pending_reqs[req_id]);
        req_id++;
    }

    // Then post all sends
    for(int r : send_peers)
    {
        MPI_Isend(send_buf.data() + send_dsp[r],
                  send_cnt[r],
                  MPI_DOUBLE,
                  r,
                  tag,
                  mpi_comm,
                  &pending_reqs[req_id]);
        req_id++;
    }

    // Wait for all operations to complete
    if(!pending_reqs.empty())
    {
        MPI_Waitall(pending_reqs.size(), pending_reqs.data(), MPI_STATUSES_IGNORE);
    }

    if(pdoms.empty())
    {
        return;
    }

    // Every polytopal vertex has a source, so every entry is written
    Node &pdom = *pdoms[0];
    for(size_t c = 0; c < values_per_vertex; c++)
    {
        std::vector<double> vals(poly_nverts);
        for(size_t j = 0; j < dest_vertices.size(); j++)
        {
            vals[dest_vertices[j]] = recv_buf[j*values_per_vertex + c];
        }

        // The destination is a field's values or an axis of the coordset
        const bool is_field = c < nf;
        if(is_field && !pdom.has_path("fields/" + fields[c]))
        {
            Node &fld = pdom["fields/" + fields[c]];
            fld["association"].set("vertex");
            fld["topology"].set(topo_name);
            fld["values"].set(vals);
            continue;
        }

        // Overwrite an existing array in place, keeping its data type
        Node &values = is_field ? pdom["fields/" + fields[c] + "/values"] :
            pdom["coordsets"][pdom["topologies"][topo_name]["coordset"].as_string()]
                ["values"][axes[c - nf]];
        if(values.number_of_children() == 0 && values.dtype().is_number() &&
           values.dtype().number_of_elements() == poly_nverts)
        {
            Node src;
            src.set_external_float64_ptr(vals.data(), poly_nverts);
            if(values.dtype().is_float64())
            {
                values.update(src);
            }
            else
            {
                Node converted;
                src.to_data_type(values.dtype().id(), converted);
                values.update(converted);
            }
        }
        else
        {
            values.set(vals);
        }
    }
}

//-------------------------------------------------------------------------
void to_polygonal(const Node &n,
                  Node &dest,
                  const std::string& name,
                  MPI_Comm comm)
{
    // Helper Functions //

    const static auto is_domain_local = [] (const conduit::Node &root, const std::string &key)
    {
        return ::conduit::blueprint::mesh::is_multi_domain(root) && root.has_child(key);
    };

    // Implementation //

    // TODO(JRC): Use widest data type available in given Node for both ints and doubles
    // TODO(JRC): Communicate this across the network?

    dest.reset();

    Node temp;

    // 3-stage Algorithm overview:
    // 1. Send data from finer meshes to coarser neighbors (stage 0)
    // 2. Process received data to fill windows between mesh levels (stage 1)
    // 3. Generate polygonal elements at refinement boundaries (stage 2)

    // poly_elems_map:
    // The outer map is keyed on a domain id.
    // The inner map is keyed on an element id, holding a vector of vertices
    // of each element.
    std::map<index_t, std::map<index_t, std::vector<index_t> > > poly_elems_map;

    // dom_to_nbr_to_xbuffer/ybuffer:
    // The outer map is keyed on the domain id for a reference domain.
    // The inner map is keyed on the domain id for a neigbor domain adjacent
    // to the reference domain.  The inner map holds a vector that serves as
    // a buffer for coordinate location values of vertices that will be shared
    // between the reference and neighbor domains.
    std::map<index_t, std::map<index_t, std::vector<double> > > dom_to_nbr_to_xbuffer;
    std::map<index_t, std::map<index_t, std::vector<double> > > dom_to_nbr_to_ybuffer;

    // dom_to_nbr_to_vtxfields:
    // The two outermost maps are keyed identically to the xbuffer/ybuffer
    // maps.  The inner may is keyed on a string from the passed-in vtxfields.
    // Each string is the name of a vertex field, and the inner map holds
    // a vector as the buffer for values of that field shared between the
    // reference and neighbor domains.
    std::map<index_t, std::map<index_t, std::map< std::string, std::vector<double> > > > dom_to_nbr_to_vtxfields;

    // dom_to_nbr_to_idbuffer:
    // Keyed like the xbuffer/ybuffer maps.  Holds, for each buffer position,
    // the vertex id within the finer neighbor domain (-1 for placeholders).
    std::map<index_t, std::map<index_t, std::vector<index_t> > > dom_to_nbr_to_idbuffer;

    const index_t my_rank = relay::mpi::rank(comm);
    const MPI_Datatype mpi_index_t =
        conduit::relay::mpi::conduit_dtype_to_mpi_dtype(DataType::index_t(1));

    // dom_to_nbr_to_new_vids:
    // Tracks new vertex ids appended to a *coarse* domain during stage 2
    // (generate_polygons) for each neighbor *domain id*. These are the fine
    // vertices inserted along coarse-fine boundaries, which need to be
    // added to the output adjsets
    std::map<index_t, std::map<index_t, std::vector<index_t>>> dom_to_nbr_to_new_vids;

    // 3-stage algorithm overview for loop of index_t si:
    // 0. Send vertex data from finer domains to coarser neighbors
    // 1. Process received data on the coarser domains
    // 2. Generate polygonal elements at coarse-fine boundaries

    const std::vector<const conduit::Node *> doms = ::conduit::blueprint::mesh::domains(n);
    for (index_t si = 0; si < 3; si++)
    {
        // TODO(JRC): Figure out better names for all of these stages.
        // TODO(JRC): Consider using a local enumeration to track this
        // instead, to have compile-time consistency.
        const std::string stage_name = (
            (si == 0) ? "send_missing_windows" : (
            (si == 1) ? "fill_all_windows" : (
            (si == 2) ? "generate_polygons" : (""))));

        for (const auto& dom_ptr : doms)
        {
            const Node &dom = *dom_ptr;
            Node &dest_dom = ::conduit::blueprint::mesh::is_multi_domain(n) ?
                dest[dom.name()] : dest;

            const Node &in_topo = dom["topologies"][name];
            const Node *in_cset = 
                bputils::find_reference_node(in_topo, "coordset");
            Node &out_cset = dest_dom["coordsets"][in_topo["coordset"].as_string()];

            // Vertex fields on the input domain
            const Node &in_fields = dom["fields"];

            std::vector<std::string> vtxfields;

            auto itr = in_fields.children();
            while(itr.has_next())
            {
                const Node &chld = itr.next();
                std::string fname = chld.name();

                if (chld.has_child("association") &&
                    chld["association"].as_string() == "vertex")
                {
                    vtxfields.push_back(fname);
                }
            }

            std::map<std::string, const Node*> in_vtxfields;
            if (!vtxfields.empty())
            {
                for (const auto& vname: vtxfields)
                {
                    if (in_fields.has_child(vname))
                    {
                        const Node &in_vtxfield = in_fields[vname];
                        in_vtxfields[vname] = &in_vtxfield;
                    }
                }
            }

            // Vertex fields on the output domain
            Node &out_fields = dest_dom["fields"];
            if (si == 0)
            {
                out_fields.set(in_fields);
            }

            std::map<std::string, Node*> out_vtxfields;
            if (!vtxfields.empty())
            {
                for (const auto& vname: vtxfields)
                {
                    if (out_fields.has_child(vname))
                    {
                        Node &out_vtxfield = out_fields[vname];
                        out_vtxfields[vname] = &out_vtxfield;
                    }
                }
            }

            const index_t domain_id = dom["state/domain_id"].to_index_t();
            const index_t level_id = dom["state/level_id"].to_index_t();
            const std::string ref_name = bputils::gen_default_name("window", domain_id);

            const index_t i_lo = in_topo["elements/origin/i0"].to_index_t();
            const index_t j_lo = in_topo["elements/origin/j0"].to_index_t();
            const index_t iwidth = in_topo["elements/dims/i"].to_index_t();
            const index_t jwidth = in_topo["elements/dims/j"].to_index_t();
            const index_t niwidth = in_topo["elements/dims/i"].to_index_t() + 1;

            // TODO(JRC): There's an implicit assumption here about each
            // domain having a 'state' path, which is optional in the general
            // case. This needs to be checked and warned about before any
            // processing occurs.
            if (si == 0)
            {
                if (level_id == 0)
                {
                    continue;
                }
            }
            else if (si == 2)
            {
                if (blueprint::mesh::coordset::uniform::verify(*in_cset, temp))
                {
                    blueprint::mesh::coordset::uniform::to_explicit(*in_cset, out_cset);
                }
                else if (blueprint::mesh::coordset::rectilinear::verify(*in_cset, temp))
                {
                    blueprint::mesh::coordset::rectilinear::to_explicit(*in_cset, out_cset);
                }
                else
                {
                    out_cset.set(*in_cset);
                }
            }

            // Get references to map objects for the current domain_id.
            auto &poly_elems = poly_elems_map[domain_id];
            auto &nbr_to_xbuffer = dom_to_nbr_to_xbuffer[domain_id];
            auto &nbr_to_ybuffer = dom_to_nbr_to_ybuffer[domain_id];
            auto &nbr_to_vtxfields = dom_to_nbr_to_vtxfields[domain_id];
            auto &nbr_to_idbuffer = dom_to_nbr_to_idbuffer[domain_id];

            // Source of each output vertex in the input mesh, written as
            // the polytopal_source_vertex_ids field.  Original vertices
            // keep their index.
            std::vector<index_t> src_domains, src_ids, src_ranks;
            if (si == 2)
            {
                const index_t nverts =
                    out_cset["values"]["x"].dtype().number_of_elements();
                src_domains.assign(nverts, domain_id);
                src_ranks.assign(nverts, my_rank);
                src_ids.resize(nverts);
                std::iota(src_ids.begin(), src_ids.end(), index_t(0));
            }

            // Process adjacency sets to find coarse-fine interfaces
            if (dom.has_path("adjsets/adjset/groups"))
            {
                NodeConstIterator grp_itr = dom["adjsets/adjset/groups"].children();
                while(grp_itr.has_next())
                {
                    const Node& group = grp_itr.next();
                    if (group.has_child("neighbors") && group.has_child("windows"))
                    {
                        temp.reset();
                        temp.set_external(DataType(group["neighbors"].dtype().id(), 1),
                                          (void*)group["neighbors"].element_ptr(1));
                        const index_t nbr_id = temp.to_index_t();
                        const std::string nbr_name = bputils::gen_default_name("domain", nbr_id);

                        const Node &in_windows = group["windows"];
                        const std::string nbr_win_name = bputils::gen_default_name("window", nbr_id);

                        const Node &ref_win = in_windows[ref_name];
                        const Node &nbr_win = in_windows[nbr_win_name];

                        const index_t nbr_level = nbr_win["level_id"].to_index_t();
                        const index_t ref_level = ref_win["level_id"].to_index_t();

                        // For si == 0, prepare data on ref_level to be
                        // given to nbr_level.  For si !=0, process data
                        // received from nbr_level.
                        //
                        // Data is given when ref_level is finer than
                        // nbr_level and data is received when ref_level
                        // is coarser than nbr_level.
                        if ((si == 0 && nbr_level < ref_level) ||
                            (si != 0 && nbr_level > ref_level))
                        {
                            const index_t ref_size_i = ref_win["dims/i"].to_index_t();
                            const index_t ref_size_j = ref_win["dims/j"].to_index_t();
                            const index_t ref_size = ref_size_i * ref_size_j;

                            const index_t nbr_size_i = nbr_win["dims/i"].to_index_t();
                            const index_t nbr_size_j = nbr_win["dims/j"].to_index_t();
                            const index_t nbr_size = nbr_size_i * nbr_size_j;

                            const index_t ratio_i = nbr_win["ratio/i"].to_index_t();
                            const index_t ratio_j = nbr_win["ratio/j"].to_index_t();

                            // If nbr_size < ref_size, then the neighbor is
                            // coarser and the domains touch at more than
                            // just a corner vertex.  If the neighbor is not
                            // local, use MPI to send data to the neighbor.
                            if (si == 0 && nbr_size < ref_size && !is_domain_local(n, nbr_name))
                            {
                                std::vector<double> xbuffer, ybuffer;
                                std::vector<index_t> idbuffer;
                                std::map< std::string, std::vector<double> > vtxbuffer;

                                const Node &fcoords = (*in_cset)["values"];

                                const index_t origin_i = ref_win["origin/i"].to_index_t();
                                const index_t origin_j = ref_win["origin/j"].to_index_t();

                                temp.reset();

                                // partial_lo and partial_hi indicate that
                                // the lower or upper vertices on the fine
                                // domain's view of the boundary, represented
                                // by ref_win, are not colocated with vertices
                                // in the coarse domain.  These indicators
                                // are used to cause special handling where
                                // placeholder data is placed into the buffers
                                // for these cases.
                                index_t part_lo = 0;
                                index_t part_hi = 0;
                                if(ref_size_i > 1)
                                {
                                    part_lo = ref_win.has_path("partial_lo/i") ? ref_win["partial_lo/i"].to_index_t() : 0;
                                    part_hi = ref_win.has_path("partial_hi/i") ? ref_win["partial_hi/i"].to_index_t() : 0;
                                }
                                else if(ref_size_j > 1)
                                {
                                    part_lo = ref_win.has_path("partial_lo/j") ? ref_win["partial_lo/j"].to_index_t() : 0;
                                    part_hi = ref_win.has_path("partial_hi/j") ? ref_win["partial_hi/j"].to_index_t() : 0;
                                }
                                const double dbl_max =
                                    std::numeric_limits<double>::max();

                                // Add placeholder data at the front of
                                // the buffers
                                if (part_lo)
                                {
                                    xbuffer.assign(part_lo, dbl_max);
                                    ybuffer.assign(part_lo, dbl_max);
                                    idbuffer.assign(part_lo, -1);

                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        vtxbuffer[vnode.first].assign(part_lo, dbl_max);
                                    }
                                }

                                auto& x_coords = fcoords["x"];
                                auto& y_coords = fcoords["y"];
                                DataType x_dtype(x_coords.dtype().id(), 1);
                                DataType y_dtype(y_coords.dtype().id(), 1);

                                if (ref_size_i == 1)
                                {
                                    // Width in i-direction == 1, extract
                                    // vertex data along j-direction

                                    const index_t icnst = origin_i - i_lo;
                                    const index_t jstart = origin_j - j_lo + part_lo;
                                    const index_t jend = jstart + ref_size_j - part_hi - part_lo;
                                    const size_t num_elements = jend - jstart;

                                    xbuffer.reserve(xbuffer.size() + num_elements);
                                    ybuffer.reserve(ybuffer.size() + num_elements);
                                    for (auto& vnode : in_vtxfields)
                                    {
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        vbuffer.reserve(vbuffer.size() + num_elements);
                                    }

                                    for (index_t jidx = jstart; jidx < jend; ++jidx)
                                    {
                                        const index_t offset = jidx * niwidth + icnst;
                                        temp.set_external(x_dtype,
                                                          (void*)x_coords.element_ptr(offset));
                                        xbuffer.push_back(temp.to_double());
                                        temp.set_external(y_dtype,
                                                          (void*)y_coords.element_ptr(offset));
                                        ybuffer.push_back(temp.to_double());
                                        idbuffer.push_back(offset);
                                    }
                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        const auto& fvalues = (*vnode.second)["values"];
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        DataType f_dtype(fvalues.dtype().id(), 1);
                                        for (index_t jidx = jstart; jidx < jend; ++jidx)
                                        {
                                            const index_t offset = jidx * niwidth + icnst;
                                            temp.set_external(f_dtype,
                                                              (void*)fvalues.element_ptr(offset));
                                            vbuffer.push_back(temp.to_double());
                                        }
                                    }
                                }
                                else if (ref_size_j == 1)
                                {
                                    // Width in j-direction == 1, extract
                                    // vertex data along i-direction

                                    const index_t jcnst = origin_j - j_lo;
                                    const index_t istart = origin_i - i_lo + part_lo;
                                    const index_t iend = istart + ref_size_i - part_hi - part_lo;
                                    const size_t num_elements = iend - istart;

                                    xbuffer.reserve(xbuffer.size() + num_elements);
                                    ybuffer.reserve(ybuffer.size() + num_elements);
                                    for (auto& vnode : in_vtxfields)
                                    {
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        vbuffer.reserve(vbuffer.size() + num_elements);
                                    }

                                    for (index_t iidx = istart; iidx < iend; ++iidx)
                                    {
                                        const index_t offset = jcnst * niwidth + iidx;
                                        temp.set_external(x_dtype,
                                                          (void*)x_coords.element_ptr(offset));
                                        xbuffer.push_back(temp.to_double());
                                        temp.set_external(y_dtype,
                                                          (void*)y_coords.element_ptr(offset));
                                        ybuffer.push_back(temp.to_double());
                                        idbuffer.push_back(offset);
                                    }
                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        const auto& fvalues = (*vnode.second)["values"];
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        DataType f_dtype(fvalues.dtype().id(), 1);

                                        for (index_t iidx = istart; iidx < iend; ++iidx)
                                        {
                                            const index_t offset = jcnst * niwidth + iidx;
                                            temp.set_external(f_dtype,
                                                              (void*)fvalues.element_ptr(offset));
                                            vbuffer.push_back(temp.to_double());
                                        }
                                    }
                                }
                                // Add placeholder data at the back
                                // of the buffers
                                if (part_hi)
                                {
                                    xbuffer.insert(xbuffer.end(), part_hi, dbl_max);
                                    ybuffer.insert(ybuffer.end(), part_hi, dbl_max);
                                    idbuffer.insert(idbuffer.end(), part_hi, -1);
                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        vbuffer.insert(vbuffer.end(), part_hi, dbl_max);
                                    }
                                }

                                const index_t nbr_rank = group["rank"].to_index_t();
                                MPI_Send(&xbuffer[0],
                                         static_cast<int>(xbuffer.size()),
                                         MPI_DOUBLE,
                                         static_cast<int>(nbr_rank),
                                         static_cast<int>(domain_id),
                                         comm);
                                MPI_Send(&ybuffer[0],
                                         static_cast<int>(ybuffer.size()),
                                         MPI_DOUBLE,
                                         static_cast<int>(nbr_rank),
                                         static_cast<int>(domain_id),
                                         comm);
                                for (const auto& vnode: in_vtxfields)
                                {
                                    auto& vbuffer = vtxbuffer[vnode.first];
                                    MPI_Send(&vbuffer[0],
                                             vbuffer.size(),
                                             MPI_DOUBLE,
                                             nbr_rank,
                                             domain_id,
                                             comm);
                                }
                                MPI_Send(&idbuffer[0],
                                         static_cast<int>(idbuffer.size()),
                                         mpi_index_t,
                                         static_cast<int>(nbr_rank),
                                         static_cast<int>(domain_id),
                                         comm);

                            }

                            // Process received vertex data to be added
                            // to elements on coarse domains.
                            else if (si == 1 && nbr_size > ref_size)
                            {
                                auto& xbuffer = nbr_to_xbuffer[nbr_id];
                                auto& ybuffer = nbr_to_ybuffer[nbr_id];
                                auto& vtxbuffer = nbr_to_vtxfields[nbr_id];
                                auto& idbuffer = nbr_to_idbuffer[nbr_id];

                                // If neighbor is non-local, receive
                                // vertex data from MPI messages.
                                if (!is_domain_local(n, nbr_name))
                                {
                                    assert(nbr_size_i == 1 || nbr_size_j == 1);
                                    size_t buf_size = nbr_size_i == 1 ?
                                                      nbr_size_j :
                                                      nbr_size_i;
                                    xbuffer.resize(buf_size);
                                    ybuffer.resize(buf_size);
                                    idbuffer.resize(buf_size);
                                    for (auto& vnode: in_vtxfields)
                                    {
                                        vtxbuffer[vnode.first].resize(buf_size);
                                    }
                   
                                    index_t nbr_rank = group["rank"].to_index_t();
                                    MPI_Recv(&xbuffer[0],
                                             static_cast<int>(xbuffer.size()),
                                             MPI_DOUBLE,
                                             static_cast<int>(nbr_rank),
                                             static_cast<int>(nbr_id),
                                             comm,
                                             MPI_STATUS_IGNORE);
                                    MPI_Recv(&ybuffer[0],
                                             static_cast<int>(ybuffer.size()),
                                             MPI_DOUBLE,
                                             static_cast<int>(nbr_rank),
                                             static_cast<int>(nbr_id),
                                             comm,
                                             MPI_STATUS_IGNORE);

                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        MPI_Recv(&vbuffer[0],
                                                 vbuffer.size(),
                                                 MPI_DOUBLE,
                                                 nbr_rank,
                                                 nbr_id,
                                                 comm,
                                                 MPI_STATUS_IGNORE);
                                    }
                                    MPI_Recv(&idbuffer[0],
                                             static_cast<int>(idbuffer.size()),
                                             mpi_index_t,
                                             static_cast<int>(nbr_rank),
                                             static_cast<int>(nbr_id),
                                             comm,
                                             MPI_STATUS_IGNORE);

                                }

                                // If neighbor is local, fill the buffers
                                // directly from the arrays on the neighbor
                                // domain.
                                else
                                {
                                    const Node& nbr_dom = n[nbr_name];
                                    const Node& nbr_coords = nbr_dom["coordsets/coords"];
                                    const Node& nbr_fields = nbr_dom["fields"];

                                    const Node& ntopo = nbr_dom["topologies"][name];
                                    index_t ni_lo = ntopo["elements/origin/i0"].to_index_t();
                                    index_t nj_lo = ntopo["elements/origin/j0"].to_index_t();
                                    index_t nbr_iwidth = ntopo["elements/dims/i"].to_index_t() + 1;

                                    // FIXME(JRC): These arrays aren't guaranteed to be double arrays;
                                    // this code must be changed to accomodate arbitrary types.
                                    const Node& fcoords = nbr_coords["values"];
                                    const double_array& xarray = fcoords["x"].as_double_array();
                                    const double_array& yarray = fcoords["y"].as_double_array();

                                    index_t origin_i = nbr_win["origin/i"].to_index_t();
                                    index_t origin_j = nbr_win["origin/j"].to_index_t();

                                    index_t istart = origin_i - ni_lo;
                                    index_t jstart = origin_j - nj_lo;
                                    index_t iend = istart + nbr_size_i;
                                    index_t jend = jstart + nbr_size_j;

                                    index_t part_lo = 0;
                                    index_t part_hi = 0;
                                    if(nbr_size_i > 1)
                                    {
                                        part_lo = nbr_win.has_path("partial_lo/i") ? nbr_win["partial_lo/i"].to_index_t() : 0;
                                        part_hi = nbr_win.has_path("partial_hi/i") ? nbr_win["partial_hi/i"].to_index_t() : 0;
                                    }
                                    else if(nbr_size_j > 1)
                                    {
                                        part_lo = nbr_win.has_path("partial_lo/j") ? nbr_win["partial_lo/j"].to_index_t() : 0;
                                        part_hi = nbr_win.has_path("partial_hi/j") ? nbr_win["partial_hi/j"].to_index_t() : 0;
                                    }

                                    const double dbl_max =
                                        std::numeric_limits<double>::max();

                                    // Add the placeholder values for
                                    // partial_lo case.
                                    if (part_lo)
                                    {
                                        if (nbr_size_i > 1)
                                        {
                                            istart += part_lo;
                                        }
                                        else if (nbr_size_j > 1)
                                        {
                                            jstart += part_lo;
                                        }

                                        xbuffer.insert(xbuffer.end(), part_lo, dbl_max);
                                        ybuffer.insert(ybuffer.end(), part_lo, dbl_max);
                                        idbuffer.insert(idbuffer.end(), part_lo, -1);
                                        for (const auto& vnode: in_vtxfields)
                                        {
                                            auto& vbuffer = vtxbuffer[vnode.first];
                                            vbuffer.insert(vbuffer.end(), part_lo, dbl_max);
                                        }

                                    }

                                    if (part_hi)
                                    {
                                        if (nbr_size_i > 1)
                                        {
                                           iend -= part_hi;
                                        } else if (nbr_size_j > 1)
                                        {
                                           jend -= part_hi;
                                        }
                                    }

                                    // Fill the buffers with vertex data
                                    // values.
                                    for (index_t jidx = jstart; jidx < jend; ++jidx)
                                    {
                                        index_t joffset = jidx*nbr_iwidth;
                                        for (index_t iidx = istart; iidx < iend; ++iidx)
                                        {
                                            index_t offset = joffset+iidx;
                                            xbuffer.push_back(xarray[offset]);
                                            ybuffer.push_back(yarray[offset]);
                                            idbuffer.push_back(offset);
                                        }
                                    }

                                    for (const auto& vnode: in_vtxfields)
                                    {
                                        const auto& fvalues = nbr_fields[vnode.first]["values"];
                                        auto& vbuffer = vtxbuffer[vnode.first];
                                        DataType f_dtype(fvalues.dtype().id(), 1);
                                        for (index_t jidx = jstart; jidx < jend; ++jidx)
                                        {
                                            index_t joffset = jidx*nbr_iwidth;
                                            for (index_t iidx = istart; iidx < iend; ++iidx)
                                            {
                                                index_t offset = joffset+iidx;

                                                temp.set_external(f_dtype,
                                                                  (void*)fvalues.element_ptr(offset));
                                                vbuffer.push_back(temp.to_double());
                                            }
                                        }
                                    }

                                    // Add the placeholder values for the
                                    // partial_hi case.
                                    if (part_hi)
                                    {
                                        xbuffer.insert(xbuffer.end(), part_hi, dbl_max);
                                        ybuffer.insert(ybuffer.end(), part_hi, dbl_max);
                                        idbuffer.insert(idbuffer.end(), part_hi, -1);
                                        for (const auto& vnode: in_vtxfields)
                                        {
                                            auto& vbuffer = vtxbuffer[vnode.first];
                                            vbuffer.insert(vbuffer.end(), part_hi, dbl_max);
                                        }
                                    }
                                }
                            }

                            // Stage 2:  Create the polygonal elements
                            else if (si == 2 && ref_size < nbr_size)
                            {
                                // Create the elements along the boundary
                                // as quads before they get extra vertex data
                                bputils::connectivity::create_elements_2d(ref_win,
                                                                          i_lo,
                                                                          j_lo,
                                                                          iwidth,
                                                                          poly_elems);

                                const index_t use_ratio = (
                                    (nbr_size_j == 1) ? ratio_i : (
                                    (nbr_size_i == 1) ? ratio_j : (0)));

                                auto& xbuffer = nbr_to_xbuffer[nbr_id];
                                auto& ybuffer = nbr_to_ybuffer[nbr_id];
                                auto& vtxbuffer = nbr_to_vtxfields[nbr_id];
                                auto& idbuffer = nbr_to_idbuffer[nbr_id];
                                const index_t src_rank = is_domain_local(n, nbr_name) ?
                                    my_rank : group["rank"].to_index_t();

                                const index_t added = (
                                    (nbr_size_j == 1) ? (xbuffer.size() - ref_size_i) : (
                                    (nbr_size_i == 1) ? (ybuffer.size() - ref_size_j) : (0)));

                                // FIXME(JRC): These arrays aren't guaranteed to be double arrays;
                                // this code must be changed to accomodate arbitrary types.
                                const auto& out_x = out_cset["values"]["x"].as_double_array();
                                const auto& out_y = out_cset["values"]["y"].as_double_array();
                                index_t new_vertex = out_x.number_of_elements();

                                const index_t out_x_size = out_x.number_of_elements();
                                const index_t out_y_size = out_y.number_of_elements();

                                // Reserve vector capacity for added vertices
                                std::vector<double> new_x;
                                std::vector<double> new_y;
                                if ((xbuffer.size()-1) % use_ratio == 0)
                                {
                                    new_x.reserve(out_x_size + added);
                                }
                                else
                                {
                                    new_x.reserve(out_x_size + 2 * added);
                                }

                                if ((ybuffer.size()-1) % use_ratio == 0)
                                {
                                    new_y.reserve(out_y_size + added);
                                }
                                else
                                {
                                    new_y.reserve(out_y_size + 2 * added);
                                }

                                const double* out_x_ptr = static_cast<const double*>(out_x.element_ptr(0));
                                const double* out_y_ptr = static_cast<const double*>(out_y.element_ptr(0));

                                new_x.insert(new_x.end(), out_x_ptr, out_x_ptr + out_x_size);
                                new_y.insert(new_y.end(), out_y_ptr, out_y_ptr + out_y_size);

                                //Reserve vector capacity for vertex fields
                                std::map<std::string, std::vector<double> > new_vfld;

                                for (const auto& vnode: out_vtxfields)
                                {
                                    auto& vbuffer = vtxbuffer[vnode.first];
                                    auto& vfld = new_vfld[vnode.first];
                                    if ((vbuffer.size()-1) % use_ratio == 0)
                                    {
                                        vfld.reserve(out_x_size + added);
                                    }
                                    else
                                    {
                                        vfld.reserve(out_x_size + 2 * added);
                                    }
                                    const auto& out_v = (*vnode.second)["values"].as_double_array();
                                    const double* out_v_ptr = static_cast<const double*>(out_v.element_ptr(0));
                                    vfld.insert(vfld.end(), out_v_ptr, out_v_ptr + out_x_size);
                                }


                                index_t part_lo = 0;
                                index_t part_hi = 0;
                                if(ref_size_i > 1)
                                {
                                    part_lo = nbr_win.has_path("partial_lo/i") ? nbr_win["partial_lo/i"].to_index_t() : 0;
                                    part_hi = nbr_win.has_path("partial_hi/i") ? nbr_win["partial_hi/i"].to_index_t() : 0;
                                }
                                else if(ref_size_j > 1)
                                {
                                    part_lo = nbr_win.has_path("partial_lo/j") ? nbr_win["partial_lo/j"].to_index_t() : 0;
                                    part_hi = nbr_win.has_path("partial_hi/j") ? nbr_win["partial_hi/j"].to_index_t() : 0;
                                }

                                // Handle cases with differing axis
                                // orientations between the neighboring
                                // domains, for meshes with block rotations.
                                // flip is set to indicate that the buffers
                                // should be traversed in reverse order.
                                bool flip = false;
                                if (group.has_child("orientation"))
                                {
                                    auto& orientation = group["orientation"].as_int_array();
                                    if (ref_size_i == 1 && orientation[0] < 0)
                                    {
                                        flip = true;
                                    }
                                    if (ref_size_j == 1 && orientation[1] < 0)
                                    {
                                        flip = true;
                                    }
                                }

                                index_t buf_size = (index_t)xbuffer.size();

                                // Build the list of fine-side vertices
                                // that should actually become new
                                // coordset points.
                                //
                                // For partial_lo/partial_hi cases,
                                // connect_elements_2d() only consumes
                                // the subset that lies in the true overlap.
                                // Trim the vertex list here to match that
                                // usage.
                                std::vector<index_t> appended_idx;
                                appended_idx.reserve(static_cast<size_t>(added));

                                if (flip)
                                {
                                    for (index_t ni = buf_size-1-part_hi;
                                         ni >= part_lo; --ni)
                                    {
                                        if (ni % use_ratio)
                                        {
                                            appended_idx.push_back(ni);
                                        }
                                    }
                                }
                                else
                                {
                                    for (index_t ni = part_lo; ni < buf_size-part_hi; ++ni)
                                    {
                                        if (ni % use_ratio)
                                        {
                                            appended_idx.push_back(ni);
                                        }
                                    }
                                }

                                index_t trim_front = 0;
                                index_t trim_back = 0;
                                if (part_lo > 1)
                                {
                                    (flip ? trim_back : trim_front) += use_ratio - part_lo;
                                }
                                if (part_hi > 1)
                                {
                                    (flip ? trim_front : trim_back) += use_ratio - part_hi;
                                }

                                // Tie-breaker for ratio=2 partial corner
                                // cases.  If a coarse element's hanging
                                // vertex is at the location of the corners
                                // of two adjacent fine domains, trim
                                // the contribution of one of the neighbors
                                // so that the vertex isn't contributed twice.
                                //
                                // Heuristic:  Trim the contribution 
                                // from the neighbor with the high-end
                                // corner.
                                if(use_ratio == 2 && part_hi == 1)
                                {
                                    (flip ? trim_front : trim_back) += 1;
                                }

                                const size_t append_begin =
                                    std::min(static_cast<size_t>(trim_front), appended_idx.size());
                                const size_t append_end =
                                    (trim_back >= static_cast<index_t>(appended_idx.size() - append_begin))
                                        ? append_begin
                                        : appended_idx.size() - static_cast<size_t>(trim_back);

                                for (size_t ai = append_begin; ai < append_end; ++ai)
                                {
                                    const index_t ni = appended_idx[ai];
                                    new_x.push_back(xbuffer[ni]);
                                    new_y.push_back(ybuffer[ni]);
                                    src_domains.push_back(nbr_id);
                                    src_ids.push_back(idbuffer[ni]);
                                    src_ranks.push_back(src_rank);
                                }

                                out_cset["values"]["x"].set(new_x);
                                out_cset["values"]["y"].set(new_y);

                                for (auto& vnode: out_vtxfields)
                                {
                                    auto& vbuffer = vtxbuffer[vnode.first];
                                    auto& vfld = new_vfld[vnode.first];
                                    for (size_t ai = append_begin; ai < append_end; ++ai)
                                    {
                                        const index_t ni = appended_idx[ai];
                                        vfld.push_back(vbuffer[ni]);
                                    }
                                    (*vnode.second)["values"].set(vfld);
                                }

                                // Record new vertex ids appended due to this
                                // neighbor. These vertices are appended
                                // contiguously starting at new_vertex.
                                const index_t added_count =
                                    static_cast<index_t>(append_end - append_begin);
                                if(group.has_child("neighbors") &&
                                   group["neighbors"].dtype().number_of_elements() >= 2)
                                {
                                    auto &new_vids =
                                        dom_to_nbr_to_new_vids[domain_id][nbr_id];
                                    new_vids.reserve(new_vids.size() +
                                                     static_cast<size_t>(added_count));
                                    for(index_t i = 0; i < added_count; ++i)
                                    {
                                        new_vids.push_back(new_vertex + i);
                                    }
                                }

                                // Connect the elements by adding the fine
                                // vertices at the coarse-fine boundaries to
                                // the coarse polygonal lelements.
                                bputils::connectivity::connect_elements_2d(ref_win,
                                                                           i_lo,
                                                                           j_lo,
                                                                           iwidth,
                                                                           use_ratio,
                                                                           new_vertex,
                                                                           poly_elems,
                                                                           flip,
                                                                           part_lo,
                                                                           part_hi);
                            }
                        }
                    }
                }
            }

            // Finalize the polygonal mesh 
            if (si == 2)
            {
                dest_dom["state"].set(dom["state"]);
                dest_dom["topologies"][name]["coordset"].set(dom["topologies"][name]["coordset"]);

                Node &src_fld = dest_dom["fields/polytopal_source_vertex_ids"];
                src_fld["association"].set("vertex");
                src_fld["topology"].set(name);
                src_fld["values/domains"].set(src_domains);
                src_fld["values/ids"].set(src_ids);
                src_fld["values/ranks"].set(src_ranks);

                Node& out_topo = dest_dom["topologies"][name];
                out_topo["type"].set("unstructured");
                out_topo["elements/shape"].set("polygonal");

                const index_t elemsize = iwidth*jwidth;

                std::vector<index_t> connect;
                std::vector<index_t> num_vertices;
                std::vector<index_t> elem_offsets;
                index_t offset_sum = 0;
                for (index_t elem = 0; elem < elemsize; ++elem)
                {
                    auto elem_itr = poly_elems.find(elem);
                    if (elem_itr == poly_elems.end())
                    {
                        // Add regular quad elements away from the
                        // coarse-fine boundaries.
                        bputils::connectivity::make_element_2d(connect, elem, iwidth);
                        num_vertices.push_back(4);
                    }
                    else
                    {
                        // Add the polygonal elements that have been
                        // created for the coarse-fine boundaries.
                        std::vector<index_t>& poly_elem = elem_itr->second;
                        connect.insert(connect.end(), poly_elem.begin(), poly_elem.end());
                        num_vertices.push_back(poly_elem.size());
                    }
                    elem_offsets.push_back(offset_sum);
                    offset_sum += num_vertices.back();
                }

                // TODO(JRC): Remove extra copy here.
                out_topo["elements/connectivity"].set(connect);
                out_topo["elements/sizes"].set(num_vertices);
                out_topo["elements/offsets"].set(elem_offsets);

                // Add vertex-based adjsets (maxshare-style) to this output domain,
                // based on the input structured adjset windows.
                if(dom.has_path("adjsets/adjset/groups"))
                {
                    const index_t niwidth = iwidth + 1;
                    const index_t num_verts =
                        out_cset["values"]["x"].dtype().number_of_elements();

                    std::map<index_t, std::vector<index_t>> vids_by_rank;
                    for(const Node &group : dom["adjsets/adjset/groups"].children())
                    {
                        if(!group.has_child("rank") || !group.has_child("windows"))
                        {
                            continue;
                        }

                        const index_t nbr_rank = group["rank"].to_index_t();
                        if(nbr_rank == my_rank)
                        {
                            continue;
                        }
                        const Node &windows = group["windows"];
                        if(!windows.has_child(ref_name))
                        {
                            continue;
                        }

                        const Node &ref_win = windows[ref_name];
                        // Determine coarse/fine relationship using the
                        // neighbor window's level.
                        //
                        // "partial_lo/partial_hi" pad the fine-side window of
                        // a coarse-fine adjacency when fine window is not
                        // an exact refinement of the coarse window.
                        // 
                        // The true overlap on the fine side is therefore:
                        //   [partial_lo, dims - partial_hi)
                        index_t nbr_id = -1;
                        if(group.has_child("neighbors") &&
                           group["neighbors"].dtype().number_of_elements() >= 2)
                        {
                            temp.reset();
                            temp.set_external(DataType(group["neighbors"].dtype().id(), 1),
                                              (void*)group["neighbors"].element_ptr(1));
                            nbr_id = temp.to_index_t();
                        }
                        const std::string nbr_win_name =
                            (nbr_id >= 0) ? bputils::gen_default_name("window", nbr_id) : std::string();
                        const index_t ref_level =
                            ref_win.has_child("level_id") ? ref_win["level_id"].to_index_t() : 0;
                        const index_t nbr_level =
                            (nbr_id >= 0 && windows[nbr_win_name].has_child("level_id"))
                                ? windows[nbr_win_name]["level_id"].to_index_t()
                                : ref_level;
                        const index_t origin_i = ref_win["origin/i"].to_index_t();
                        const index_t origin_j = ref_win["origin/j"].to_index_t();
                        const index_t dims_i   = ref_win["dims/i"].to_index_t();
                        const index_t dims_j   = ref_win["dims/j"].to_index_t();

                        const bool coarse_side = ref_level < nbr_level;
                        const bool fine_side = ref_level > nbr_level;

                        // Helper to read partial_lo/partial_hi from a window for a given dimension
                        auto read_partial = [](const Node &win, char dim) -> std::pair<index_t, index_t> {
                            const std::string lo_path = std::string("partial_lo/") + dim;
                            const std::string hi_path = std::string("partial_hi/") + dim;

                            const index_t lo = win.has_path(lo_path) ? win[lo_path].to_index_t() : 0;
                            const index_t hi = win.has_path(hi_path) ? win[hi_path].to_index_t() : 0;

                            return {lo, hi};
                        };

                        index_t raw_part_lo = 0;
                        index_t raw_part_hi = 0;
                        if(fine_side && (dims_i > 1 || dims_j > 1))
                        {
                            const char dim = (dims_i > 1) ? 'i' : 'j';
                            std::tie(raw_part_lo, raw_part_hi) = read_partial(ref_win, dim);
                        }
                        else if(coarse_side && nbr_id >= 0 && (dims_i > 1 || dims_j > 1))
                        {
                            const Node& nbr_win = windows[nbr_win_name];
                            const char dim = (dims_i > 1) ? 'i' : 'j';
                            std::tie(raw_part_lo, raw_part_hi) = read_partial(nbr_win, dim);
                        }

                        // partial_lo/partial_hi count padded fine-side samples.
                        //
                        // When this domain is the fine side, the structured boundary walk
                        // honors the raw counts directly.
                        //
                        // When this domain is the coarse side, at most one coarse endpoint
                        // can be trimmed away on each side (the rest of the overlap is
                        // represented by appended hanging-node vertices).
                        index_t structured_trim_lo = fine_side ? raw_part_lo : (coarse_side && raw_part_lo > 0 ? 1 : 0);
                        index_t structured_trim_hi = fine_side ? raw_part_hi : (coarse_side && raw_part_hi > 0 ? 1 : 0);

                        auto &vids = vids_by_rank[nbr_rank];

                        // Use orientation hints to traverse the boundary in a way that
                        // matches the neighbor's sense of direction.
                        bool flip = false;
                        if(group.has_child("orientation"))
                        {
                            const auto &orientation = group["orientation"].as_int_array();
                            const index_t idx = (dims_i == 1) ? 0 : 1;
                            flip = (orientation.number_of_elements() > idx && orientation[idx] < 0);
                        }

                        // Collect vertex IDs along the adjacency boundary
                        if(dims_i == 1 && dims_j == 1)
                        {
                            if(structured_trim_lo + structured_trim_hi < 1)
                            {
                                const index_t vid = (origin_j - j_lo) * niwidth + (origin_i - i_lo);
                                if(vid >= 0 && vid < num_verts)
                                {
                                    vids.push_back(vid);
                                }
                            }
                        }
                        else if(dims_i == 1 || dims_j == 1)
                        {
                            const bool walk_j = (dims_i == 1);
                            const index_t start = walk_j ? origin_j + structured_trim_lo : origin_i + structured_trim_lo;
                            const index_t end = walk_j ? origin_j + dims_j - structured_trim_hi : origin_i + dims_i - structured_trim_hi;
                            const index_t fixed = walk_j ? origin_i : origin_j;

                            if(flip)
                            {
                                for(index_t idx = end; idx-- > start;)
                                {
                                    const index_t vid = walk_j ? (idx - j_lo) * niwidth + (fixed - i_lo)
                                                               : (fixed - j_lo) * niwidth + (idx - i_lo);
                                    if(vid >= 0 && vid < num_verts)
                                    {
                                        vids.push_back(vid);
                                    }
                                }
                            }
                            else
                            {
                                for(index_t idx = start; idx < end; ++idx)
                                {
                                    const index_t vid = walk_j ? (idx - j_lo) * niwidth + (fixed - i_lo)
                                                               : (fixed - j_lo) * niwidth + (idx - i_lo);
                                    if(vid >= 0 && vid < num_verts)
                                    {
                                        vids.push_back(vid);
                                    }
                                }
                            }
                        }

                        // If this domain is coarse relative to this neighbor,
                        // include any new vertices that were appended during
                        // coarse-fine processing.
                        auto dom_it = dom_to_nbr_to_new_vids.find(domain_id);
                        if(ref_level < nbr_level &&
                           dom_it != dom_to_nbr_to_new_vids.end() &&
                           nbr_id >= 0)
                        {
                            auto nbr_it = dom_it->second.find(nbr_id);
                            if(nbr_it != dom_it->second.end())
                            {
                                vids.insert(vids.end(),
                                            nbr_it->second.begin(),
                                            nbr_it->second.end());
                            }
                        }
                    }

                    if(!vids_by_rank.empty())
                    {
                        const std::string adjset_name = name + "_adjset";
                        Node &adjset = dest_dom["adjsets"][adjset_name];
                        adjset["topology"] = name;
                        adjset["association"] = "vertex";
                        Node &groups = adjset["groups"];
                        groups.reset();

                        for(auto &kv : vids_by_rank)
                        {
                            const index_t nbr_rank = kv.first;
                            std::vector<index_t> &vids = kv.second;
                            if(vids.empty())
                            {
                                continue;
                            }

                            // De-duplicate while preserving order.
                            std::unordered_set<index_t> seen;
                            seen.reserve(static_cast<size_t>(vids.size()));
                            std::vector<index_t> ordered_unique;
                            ordered_unique.reserve(vids.size());
                            for(const index_t v : vids)
                            {
                                if(v < 0 || v >= num_verts)
                                {
                                    continue;
                                }
                                if(seen.insert(v).second)
                                {
                                    ordered_unique.push_back(v);
                                }
                            }

                            // Store groups as a list as expected by
                            // Partitioner::combine() 
                            Node &grp = groups.append();
                            grp["neighbors"].set(nbr_rank);
                            grp["values"].set(ordered_unique);
                        }
                    }
                }
            }
        }
    }
}

void
partition(const conduit::Node &n_mesh,
          const conduit::Node &options,
          conduit::Node &output,
          MPI_Comm comm)
{
    ParallelPartitioner p(comm);
    output.reset();

    // Partitioners on different ranks ought to return the same value but
    // perhaps some did not when they examined their own domains against
    // selection.
    int iinit, ginit;
    iinit = p.initialize(n_mesh, options) ? 1 : 0;
    MPI_Allreduce(&iinit, &ginit, 1, MPI_INT, MPI_MAX, comm);
    if(ginit > 0)
    {
        p.split_selections();
       p.execute(output);
    }
}

void
partition_map_back(const conduit::Node& repart_mesh,
                   const conduit::Node& options,
                   conduit::Node& orig_mesh,
                   MPI_Comm comm)
{
    ParallelPartitioner p(comm);
    p.map_back_fields(repart_mesh, options, orig_mesh);
}

//-----------------------------------------------------------------------------
void
find_delegate_domain(const conduit::Node &n,
                     conduit::Node &domain,
                     MPI_Comm comm)
{
    const index_t par_rank = relay::mpi::rank(comm);
    const index_t par_size = relay::mpi::size(comm);

    const std::vector<const Node *> domains = ::conduit::blueprint::mesh::domains(n);
    const index_t local_ind = domains.empty() ? 0 : 1;

    std::vector<int64> local_ind_list(par_size, 0);
    local_ind_list[par_rank] = local_ind;

    Node local_ind_node, global_ind_node;
    local_ind_node.set_external(&local_ind_list[0], local_ind_list.size());
    relay::mpi::sum_all_reduce(local_ind_node, global_ind_node, comm);

    Node temp;
    index_t min_delegate_rank = -1;
    for(index_t ri = 0; ri < par_size && min_delegate_rank == -1; ri++)
    {
        temp.set_external(DataType(global_ind_node.dtype().id(), 1),
            global_ind_node.element_ptr(ri));

        const index_t rank_ind = temp.to_index_t();
        if(rank_ind == 1)
        {
            min_delegate_rank = ri;
        }
    }

    if(min_delegate_rank != -1)
    {
        if(par_rank == min_delegate_rank)
        {
            // TODO(JRC): Consider using a more consistent evaluation for the
            // "first" domain (e.g. the domain with the lowest "state/domain_id"
            // value).
            domain.set(*domains[0]);
        }
        relay::mpi::broadcast_using_schema(domain, min_delegate_rank, comm);
    }
}

//-----------------------------------------------------------------------------
void match_nbr_elems(detail::PolyBndry& pbnd,
                     std::map<index_t, bputils::connectivity::ElemType>& nbr_elems,
                     std::map<index_t, bputils::connectivity::SubelemMap>& allfaces_map,
                     const Node& ref_topo,
                     const Node& ref_win,
                     const Node& nbr_win,
                     index_t nbr_iwidth, index_t nbr_jwidth,
                     index_t nbr_kwidth,
                     index_t ni_lo, index_t nj_lo, index_t nk_lo,
                     index_t ratio_i, index_t ratio_j, index_t ratio_k,
                     bool local)
{
    index_t nbr_size_i = nbr_win["dims/i"].to_index_t();
    index_t nbr_size_j = nbr_win["dims/j"].to_index_t();
    index_t nbr_size_k = nbr_win["dims/k"].to_index_t();

    index_t ri_lo = ref_topo["elements/origin/i0"].to_index_t();
    index_t rj_lo = ref_topo["elements/origin/j0"].to_index_t();
    index_t rk_lo = ref_topo["elements/origin/k0"].to_index_t();

    index_t ref_iwidth = ref_topo["elements/dims/i"].to_index_t();
    index_t ref_jwidth = ref_topo["elements/dims/j"].to_index_t();

    index_t ref_origin_i = ref_win["origin/i"].to_index_t();
    index_t ref_origin_j = ref_win["origin/j"].to_index_t();
    index_t ref_origin_k = ref_win["origin/k"].to_index_t();

    index_t origin_i = nbr_win["origin/i"].to_index_t();
    index_t origin_j = nbr_win["origin/j"].to_index_t();
    index_t origin_k = nbr_win["origin/k"].to_index_t();

    index_t side = pbnd.side;

    if (side == 0 || side == 1)
    {
        pbnd.m_nbrs_per_face = static_cast<size_t>(ratio_j*ratio_k);

        index_t nside = (side+1)%2;     //nbr side counterpart to  ref side
        index_t shift = -(nside%2); //0 on low side, -1 on high side
        index_t icnst = origin_i - ni_lo + shift;
        index_t jstart = origin_j;
        index_t jend = jstart + nbr_size_j - 1;
        index_t kstart = origin_k;
        index_t kend = kstart + nbr_size_k - 1;

        index_t rshift = -(side%2);
        index_t ricnst = ref_origin_i - ri_lo + rshift;

        for (index_t kidx = kstart; kidx < kend; ++kidx)
        {
            index_t rkidx = kidx/ratio_k;
            index_t nk = kidx - nk_lo;
            index_t rk = rkidx - rk_lo;
            index_t nkoffset = icnst + nk*nbr_iwidth*nbr_jwidth;
            index_t rkoffset = ricnst + rk*ref_iwidth*ref_jwidth;
            for (index_t jidx = jstart; jidx < jend; ++jidx)
            {
                index_t rjidx = jidx/ratio_j;
                index_t nj = jidx - nj_lo;
                index_t rj = rjidx - rj_lo;
                index_t noffset = nkoffset + nj*nbr_iwidth;
                index_t roffset = rkoffset + rj*ref_iwidth;

                pbnd.m_nbr_elems[roffset].push_back(noffset);

                if (local)
                {
                    auto& nbr_elem = nbr_elems[noffset];
                    index_t face_id =
                        nside == 0 ?
                        nbr_elem[0] :
                        nbr_elem[1];
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id = face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        allfaces_map[pbnd.m_nbr_id][face_id];
                }
                else
                {
                    std::vector<index_t> nbr_elem;
                    std::map< index_t, std::vector<index_t> > elem_faces;
                    bputils::connectivity::make_element_3d(nbr_elem,
                                                           noffset,
                                                           nbr_iwidth,
                                                           nbr_jwidth,
                                                           nbr_kwidth,
                                                           elem_faces);

                    index_t jfoffset = nj*(nbr_iwidth+1);
                    index_t kfoffset = nk*nbr_jwidth*(nbr_iwidth+1);
                    index_t face_id;
                    if (nside == 0)
                    {
                        face_id =
                            icnst + jfoffset + kfoffset;
                    }
                    else
                    {
                        face_id =
                            icnst + jfoffset + kfoffset + 1;
                    }
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id =
                        face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        elem_faces[face_id];
                }
            }
        }
    }
    else if (side == 2 || side == 3)
    {
        pbnd.m_nbrs_per_face = static_cast<size_t>(ratio_i*ratio_k);

        index_t jface_start = (nbr_iwidth+1)*nbr_jwidth*nbr_kwidth;
        index_t nside = 2 + (side+1)%2;     //nbr side counterpart to  ref side
        index_t shift = -(nside%2); //0 on low side, -1 on high side
        index_t jcnst = origin_j - nj_lo + shift;
        index_t istart = origin_i;
        index_t iend = istart + nbr_size_i - 1;
        index_t kstart = origin_k;
        index_t kend = kstart + nbr_size_k - 1;

        index_t rshift = -(side%2);
        index_t rjcnst = ref_origin_j - rj_lo + rshift;

        for (index_t kidx = kstart; kidx < kend; ++kidx)
        {
            index_t rkidx = kidx/ratio_k;
            index_t nk = kidx - nk_lo;
            index_t rk = rkidx - rk_lo;
            index_t nkoffset = nk*nbr_iwidth*nbr_jwidth;
            index_t rkoffset = rk*ref_iwidth*ref_jwidth;
            for (index_t iidx = istart; iidx < iend; ++iidx)
            {
                index_t riidx = iidx/ratio_i;
                index_t ni = iidx - ni_lo;
                index_t ri = riidx - ri_lo;
                index_t noffset = nkoffset + jcnst*nbr_iwidth + ni;
                index_t roffset = rkoffset + rjcnst*ref_iwidth + ri;

                pbnd.m_nbr_elems[roffset].push_back(noffset);

                if (local)
                {
                    auto& nbr_elem = nbr_elems[noffset];
                    index_t face_id =
                        nside == 2 ?
                        nbr_elem[2] :
                        nbr_elem[3];
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id = face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        allfaces_map[pbnd.m_nbr_id][face_id];
                }
                else
                {
                    std::vector<index_t> nbr_elem;
                    std::map< index_t, std::vector<index_t> > elem_faces;
                    bputils::connectivity::make_element_3d(nbr_elem,
                                                           noffset,
                                                           nbr_iwidth,
                                                           nbr_jwidth,
                                                           nbr_kwidth,
                                                           elem_faces);

                    index_t ifoffset = ni;
                    index_t kfoffset = nk*(nbr_jwidth+1)*nbr_iwidth;
                    index_t face_id;
                    if (nside == 2)
                    {
                        face_id =
                            jface_start +
                            nbr_iwidth*jcnst + ifoffset + kfoffset;
                    }
                    else
                    {
                        face_id =
                            jface_start +
                            nbr_iwidth*(jcnst+1) + ifoffset + kfoffset;
                    }
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id =
                        face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        elem_faces[face_id];
                }
            }
        }
    }
    else if (side == 4 || side == 5)
    {
        pbnd.m_nbrs_per_face = static_cast<size_t>(ratio_i*ratio_j);

        index_t jface_start = (nbr_iwidth+1)*nbr_jwidth*nbr_kwidth;
        index_t kface_start = jface_start +
                              nbr_iwidth*(nbr_jwidth+1)*nbr_kwidth;
        index_t nside = 4 + (side+1)%2;     //nbr side counterpart to  ref side
        index_t shift = -(nside%2); //0 on low side, -1 on high side
        index_t kcnst = origin_k - nk_lo + shift;
        index_t jstart = origin_j;
        index_t jend = jstart + nbr_size_j - 1;
        index_t istart = origin_i;
        index_t iend = istart + nbr_size_i - 1;

        index_t rshift = -(side%2);
        index_t rkcnst = ref_origin_k - rk_lo + rshift;

        for (index_t jidx = jstart; jidx < jend; ++jidx)
        {
            index_t rjidx = jidx/ratio_j;
            index_t nj = jidx - nj_lo;
            index_t rj = rjidx - rj_lo;
            index_t njoffset = kcnst*nbr_iwidth*nbr_jwidth + nj*nbr_iwidth;
            index_t rjoffset = rkcnst*ref_iwidth*ref_jwidth + rj*ref_iwidth;
            for (index_t iidx = istart; iidx < iend; ++iidx)
            {
                index_t riidx = iidx/ratio_i;
                index_t ni = iidx - ni_lo;
                index_t ri = riidx - ri_lo;
                index_t noffset = njoffset + ni;
                index_t roffset = rjoffset + ri;

                pbnd.m_nbr_elems[roffset].push_back(noffset);

                if (local)
                { 
                    auto& nbr_elem = nbr_elems[noffset];
                    index_t face_id =
                        nside == 4 ?
                        nbr_elem[4] :
                        nbr_elem[5];
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id = face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        allfaces_map[pbnd.m_nbr_id][face_id];
                }
                else
                {
                    std::vector<index_t> nbr_elem;
                    std::map< index_t, std::vector<index_t> > elem_faces;
                    bputils::connectivity::make_element_3d(nbr_elem,
                                                           noffset,
                                                           nbr_iwidth,
                                                           nbr_jwidth,
                                                           nbr_kwidth,
                                                           elem_faces);
                    index_t ifoffset = ni;
                    index_t jfoffset = nj*nbr_iwidth;
                    index_t face_id;
                    if (nside == 4)
                    {
                        face_id =
                            kface_start +
                            nbr_iwidth*nbr_jwidth*kcnst + ifoffset + jfoffset;
                    }
                    else
                    {
                        face_id =
                            kface_start +
                            nbr_iwidth*nbr_jwidth*(kcnst+1) + ifoffset + jfoffset;
                    }
                    pbnd.m_nbr_faces[roffset][noffset].m_face_id =
                        face_id;
                    pbnd.m_nbr_faces[roffset][noffset].m_fine_subelem =
                        elem_faces[face_id];
                } 
            }
        }
    }
    else
    {
        //not a side
    }

}


//-------------------------------------------------------------------------
void fix_duplicated_vertices(std::set<index_t>& check_verts,
std::vector<index_t>& elem,
bputils::connectivity::SubelemMap& allfaces,
        const double_array& xarray,
        const double_array& yarray,
        const double_array& zarray)
{

    double eps = sqrt(std::numeric_limits<double>::epsilon());

    std::set<index_t> erase_verts;
    for (auto it0 = check_verts.begin(); it0 != check_verts.end(); ++it0)
    {
        const index_t& v0 = *it0;
        double x0 = xarray[v0]; 
        double y0 = yarray[v0]; 
        double z0 = zarray[v0]; 

        auto it1 = it0;
        ++it1;

        for ( ; it1 != check_verts.end(); ++it1)
        {
            const index_t& v1 = *it1;
            double x1 = xarray[v1];
            double y1 = yarray[v1];
            double z1 = zarray[v1];
            double xdiff = x0-x1;
            double ydiff = y0-y1;
            double zdiff = z0-z1;
            double distsqr = xdiff*xdiff+ydiff*ydiff+zdiff*zdiff;

            if (distsqr < eps)
            {
                for (auto eitr = elem.begin(); eitr != elem.end(); ++eitr)
                {
                    auto& face = allfaces[*eitr]; 
                    for (auto fitr = face.begin(); fitr != face.end(); ++fitr)
                    {
                        index_t& vert = *fitr;
                        if (vert == v1)
                        {
                            vert = v0;
                        }
                    }
                }
                erase_verts.insert(v1);
            }
        }
    }

    for (auto ev = erase_verts.begin(); ev != erase_verts.end(); ++ev)
    {
        check_verts.erase(*ev);
    }
}

//-------------------------------------------------------------------------
void to_polyhedral(const Node &n,
                   Node &dest,
                   const std::string& name,
                   MPI_Comm comm)
{
    dest.reset();

    Node temp;

    index_t par_rank = relay::mpi::rank(comm);

    NodeConstIterator itr = n.children();

    std::map<index_t, std::map<index_t, bputils::connectivity::ElemType> > poly_elems_map;
    std::map<index_t, std::map<index_t, std::set<index_t> > > new_vert_map;
    std::map<index_t, std::map<index_t, std::set<index_t> > > new_face_map;
    std::map<index_t, bputils::connectivity::SubelemMap> allfaces_map;

    std::map<index_t, std::vector<index_t> > elem_connect;
    std::map<index_t, std::vector<index_t> > elem_sizes;
    std::map<index_t, std::vector<index_t> > elem_offsets;
    std::map<index_t, std::vector<index_t> > subelem_connect;
    std::map<index_t, std::vector<index_t> > subelem_sizes;
    std::map<index_t, std::vector<index_t> > subelem_offsets;

    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();
        dest[domain_name]["state"] = chld["state"];
        const Node& in_coords = chld["coordsets/coords"];
        const Node& in_topo = chld["topologies"][name];

        index_t iwidth = in_topo["elements/dims/i"].to_index_t();
        index_t jwidth = in_topo["elements/dims/j"].to_index_t();
        index_t kwidth = in_topo["elements/dims/k"].to_index_t();

        Node& out_coords = dest[domain_name]["coordsets/coords"];

        index_t domain_id = chld["state/domain_id"].to_index_t();
        Node& out_values = out_coords["values"];
        if (in_coords["type"].as_string() == "uniform")
        {
            blueprint::mesh::coordset::uniform::to_explicit(in_coords, out_coords);
        }
        else
        {
            out_coords["type"] = in_coords["type"];
            const Node& in_values = in_coords["values"];
            out_values = in_values;
        }

        auto& poly_elems = poly_elems_map[domain_id];
        auto& allfaces = allfaces_map[domain_id];

        index_t elemsize = iwidth*jwidth*kwidth;

        for (index_t elem = 0; elem < elemsize; ++elem)
        {
            bputils::connectivity::make_element_3d(poly_elems[elem],
                                                   elem,
                                                   iwidth,
                                                   jwidth,
                                                   kwidth,
                                                   allfaces);
        }
    }

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        const Node& in_topo = chld["topologies"][name];

        const Node *in_cset = bputils::find_reference_node(in_topo, "coordset");

        const index_t i_lo = in_topo["elements/origin/i0"].to_index_t();
        const index_t j_lo = in_topo["elements/origin/j0"].to_index_t();
        const index_t k_lo = in_topo["elements/origin/k0"].to_index_t();
        const index_t niwidth = in_topo["elements/dims/i"].to_index_t() + 1;
        const index_t njwidth = in_topo["elements/dims/j"].to_index_t() + 1;

        const Node* in_parent = chld.parent();

        std::ostringstream win_oss;
        win_oss << "window_" << std::setw(6) << std::setfill('0') << domain_id;
        std::string win_name = win_oss.str();

        if (chld.has_path("adjsets/adjset/groups"))
        {
            const Node& in_groups = chld["adjsets/adjset/groups"];
            NodeConstIterator grp_itr = in_groups.children();
            while(grp_itr.has_next())
            {
                const Node& group = grp_itr.next();
                if (group.has_child("neighbors") && group.has_child("windows"))
                {
                    temp.reset();
                    temp.set_external(DataType(group["neighbors"].dtype().id(), 1),
                                      (void*)group["neighbors"].element_ptr(1));
                    const index_t nbr_id = temp.to_index_t();
                    const Node& in_windows = group["windows"];
                    std::ostringstream nw_oss;
                    nw_oss << "window_" << std::setw(6)
                            << std::setfill('0') << nbr_id;
                    std::string nbr_win_name = nw_oss.str();

                    const Node& ref_win = in_windows[win_name];
                    const Node& nbr_win = in_windows[nbr_win_name];

                    if (nbr_win["level_id"].to_index_t() < ref_win["level_id"].to_index_t())
                    {
                        index_t ref_size_i = ref_win["dims/i"].to_index_t();
                        index_t ref_size_j = ref_win["dims/j"].to_index_t();
                        index_t ref_size_k = ref_win["dims/k"].to_index_t();
                        index_t ref_size = ref_size_i*ref_size_j*ref_size_k;

                        index_t nbr_size_i = nbr_win["dims/i"].to_index_t();
                        index_t nbr_size_j = nbr_win["dims/j"].to_index_t();
                        index_t nbr_size_k = nbr_win["dims/k"].to_index_t();
                        index_t nbr_size = nbr_size_i*nbr_size_j*nbr_size_k;

                        if (nbr_size < ref_size)
                        {
                            std::ostringstream nbr_oss;
                            nbr_oss << "domain_" << std::setw(6)
                                    << std::setfill('0') << nbr_id;
                            std::string nbr_name = nbr_oss.str();

                            bool is_side = true;
                            if (nbr_size_i * nbr_size_j == 1 ||
                                nbr_size_i * nbr_size_k == 1 ||
                                nbr_size_j * nbr_size_k == 1)
                            {
                                is_side = false;
                            }

                            if (is_side && !in_parent->has_child(nbr_name))
                            {
                                index_t buffer[6];
                                buffer[0] = in_topo["elements/dims/i"].to_index_t();
                                buffer[1] = in_topo["elements/dims/j"].to_index_t();
                                buffer[2] = in_topo["elements/dims/k"].to_index_t();
                                buffer[3] = in_topo["elements/origin/i0"].to_index_t();
                                buffer[4] = in_topo["elements/origin/j0"].to_index_t();
                                buffer[5] = in_topo["elements/origin/k0"].to_index_t();

                                index_t nbr_rank = group["rank"].to_index_t();
                                MPI_Send(buffer,
                                         6,
                                         MPI_INT64_T,
                                         nbr_rank,
                                         domain_id,
                                         comm);

                                std::vector<index_t> vertices;
                                std::vector<double> xbuffer, ybuffer, zbuffer;
                                const Node &fcoords = (*in_cset)["values"];

                                const index_t origin_i = ref_win["origin/i"].to_index_t();
                                const index_t origin_j = ref_win["origin/j"].to_index_t();
                                const index_t origin_k = ref_win["origin/k"].to_index_t();

                                Node temp;

                                if (ref_size_i == 1)
                                {
                                    const index_t icnst = origin_i - i_lo;
                                    const index_t jstart = origin_j - j_lo;
                                    const index_t jend = jstart + ref_size_j;
                                    const index_t kstart = origin_k - k_lo;
                                    const index_t kend = kstart + ref_size_k;
                                    for (index_t kidx = kstart; kidx < kend; ++kidx)
                                    {
                                        const index_t koffset = kidx * niwidth * njwidth;
                                        for (index_t jidx = jstart; jidx < jend; ++jidx)
                                        {
                                            const index_t offset = koffset + jidx * niwidth + icnst;
                                            vertices.push_back(offset);
                                            temp.set_external(DataType(fcoords["x"].dtype().id(), 1),
                                                              (void*)fcoords["x"].element_ptr(offset));
                                            xbuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["y"].dtype().id(), 1),
                                                              (void*)fcoords["y"].element_ptr(offset));
                                            ybuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["z"].dtype().id(), 1),
                                                              (void*)fcoords["z"].element_ptr(offset));
                                            zbuffer.push_back(temp.to_double());
                                        }
                                    }
                                }
                                else if (ref_size_j == 1)
                                {
                                    const index_t istart = origin_i - i_lo;
                                    const index_t iend = istart + ref_size_i;
                                    const index_t jcnst = origin_j - j_lo;
                                    const index_t kstart = origin_k - k_lo;
                                    const index_t kend = kstart + ref_size_k;
                                    for (index_t kidx = kstart; kidx < kend; ++kidx)
                                    {
                                        const index_t koffset = kidx * niwidth * njwidth;
                                        for (index_t iidx = istart; iidx < iend; ++iidx)
                                        {
                                            const index_t offset = koffset + jcnst * niwidth + iidx;
                                            vertices.push_back(offset);
                                            temp.set_external(DataType(fcoords["x"].dtype().id(), 1),
                                                              (void*)fcoords["x"].element_ptr(offset));
                                            xbuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["y"].dtype().id(), 1),
                                                              (void*)fcoords["y"].element_ptr(offset));
                                            ybuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["z"].dtype().id(), 1),
                                                              (void*)fcoords["z"].element_ptr(offset));
                                            zbuffer.push_back(temp.to_double());
                                        }
                                    }
                                }
                                else
                                {
                                    const index_t istart = origin_i - i_lo;
                                    const index_t iend = istart + ref_size_i;
                                    const index_t jstart = origin_j - j_lo;
                                    const index_t jend = jstart + ref_size_j;
                                    const index_t kcnst = origin_k - k_lo;
                                    const index_t koffset = kcnst * niwidth * njwidth;
                                    for (index_t jidx = jstart; jidx < jend; ++jidx)
                                    {
                                        const index_t joffset = jidx * niwidth;
                                        for (index_t iidx = istart; iidx < iend; ++iidx)
                                        {
                                            const index_t offset = koffset + joffset + iidx;
                                            vertices.push_back(offset);
                                            temp.set_external(DataType(fcoords["x"].dtype().id(), 1),
                                                              (void*)fcoords["x"].element_ptr(offset));
                                            xbuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["y"].dtype().id(), 1),
                                                              (void*)fcoords["y"].element_ptr(offset));
                                            ybuffer.push_back(temp.to_double());
                                            temp.set_external(DataType(fcoords["z"].dtype().id(), 1),
                                                              (void*)fcoords["z"].element_ptr(offset));
                                            zbuffer.push_back(temp.to_double());
                                        }
                                    }
                                }


                                MPI_Send(&vertices[0],
                                         vertices.size(),
                                         MPI_INT64_T,
                                         nbr_rank,
                                         domain_id,
                                         comm);
                                MPI_Send(&xbuffer[0],
                                         xbuffer.size(),
                                         MPI_DOUBLE,
                                         nbr_rank,
                                         domain_id,
                                         comm);
                                MPI_Send(&ybuffer[0],
                                         ybuffer.size(),
                                         MPI_DOUBLE,
                                         nbr_rank,
                                         domain_id,
                                         comm);
                                MPI_Send(&zbuffer[0],
                                         zbuffer.size(),
                                         MPI_DOUBLE,
                                         nbr_rank,
                                         domain_id,
                                         comm);


                            }
                        }
                    }
                }
            }
        }
    }

    //Outer map: domain_id, inner map: nbr_id to detail::PolyBndry
    std::map<index_t, std::map<index_t, detail::PolyBndry> > poly_bndry_map;

    std::map<index_t, std::vector<index_t> > nbr_ratio;

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        auto& poly_elems = poly_elems_map[domain_id];

        const Node& in_topo = chld["topologies"][name];

        index_t iwidth = in_topo["elements/dims/i"].to_index_t();
        index_t jwidth = in_topo["elements/dims/j"].to_index_t();

        index_t i_lo = in_topo["elements/origin/i0"].to_index_t();
        index_t j_lo = in_topo["elements/origin/j0"].to_index_t();
        index_t k_lo = in_topo["elements/origin/k0"].to_index_t();

        const Node* in_parent = chld.parent();

        std::ostringstream win_oss;
        win_oss << "window_" << std::setw(6) << std::setfill('0') << domain_id;
        std::string win_name = win_oss.str();

        if (chld.has_path("adjsets/adjset/groups"))
        {
            const Node& in_groups = chld["adjsets/adjset/groups"];
            NodeConstIterator grp_itr = in_groups.children();
            while(grp_itr.has_next())
            {
                const Node& group = grp_itr.next();

                if (group.has_child("neighbors") && group.has_child("windows"))
                {
                    temp.reset();
                    temp.set_external(DataType(group["neighbors"].dtype().id(), 1),
                                      (void*)group["neighbors"].element_ptr(1));
                    const index_t nbr_id = temp.to_index_t();
                    const Node& in_windows = group["windows"];
                    std::ostringstream nw_oss;
                    nw_oss << "window_" << std::setw(6)
                            << std::setfill('0') << nbr_id;
                    std::string nbr_win_name = nw_oss.str();

                    const Node& ref_win = in_windows[win_name];
                    const Node& nbr_win = in_windows[nbr_win_name];
                    if (nbr_win["level_id"].to_index_t() > ref_win["level_id"].to_index_t())
                    {
                        index_t ratio_i = nbr_win["ratio/i"].to_index_t();
                        index_t ratio_j = nbr_win["ratio/j"].to_index_t();
                        index_t ratio_k = nbr_win["ratio/k"].to_index_t();

                        nbr_ratio[domain_id] = {ratio_i, ratio_j, ratio_k};

                        index_t ref_size_i = ref_win["dims/i"].to_index_t();
                        index_t ref_size_j = ref_win["dims/j"].to_index_t();
                        index_t ref_size_k = ref_win["dims/k"].to_index_t();
                        index_t ref_size = ref_size_i*ref_size_j*ref_size_k;

                        index_t nbr_size_i = nbr_win["dims/i"].to_index_t();
                        index_t nbr_size_j = nbr_win["dims/j"].to_index_t();
                        index_t nbr_size_k = nbr_win["dims/k"].to_index_t();
                        index_t nbr_size = nbr_size_i*nbr_size_j*nbr_size_k;

                        if (nbr_size > ref_size)
                        {
                            index_t origin_i = ref_win["origin/i"].to_index_t();
                            index_t origin_j = ref_win["origin/j"].to_index_t();
                            index_t origin_k = ref_win["origin/k"].to_index_t();

                            detail::PolyBndry& pbnd = poly_bndry_map[domain_id][nbr_id];

                            if (ref_size_i == 1 && ref_size_j != 1 &&
                                ref_size_k != 1)
                            {
                                index_t shift = 0;
                                if (origin_i == i_lo)
                                {
                                    pbnd.side = 0;
                                }
                                else
                                {
                                    pbnd.side = 1;
                                    shift = -1;
                                }
                                index_t icnst = origin_i - i_lo + shift;
                                index_t jstart = origin_j - j_lo;
                                index_t jend = jstart + ref_size_j - 1;
                                index_t kstart = origin_k - k_lo;
                                index_t kend = kstart + ref_size_k - 1;
                                for (index_t kidx = kstart; kidx < kend; ++kidx)
                                    {
                                    index_t koffset = icnst + kidx*iwidth*jwidth;
                                    for (index_t jidx = jstart; jidx < jend; ++jidx)
                                    {
                                        index_t offset = koffset + jidx*iwidth;
                                        pbnd.m_elems.push_back(offset);
                                        pbnd.m_bface[offset] =
                                            pbnd.side == 0 ?
                                            poly_elems[offset][0] :
                                            poly_elems[offset][1];
                                    }
                                }
                            }
                            else if (ref_size_j == 1 && ref_size_i != 1 &&
                                     ref_size_k != 1)
                            {
                                index_t shift = 0;
                                if (origin_j == j_lo)
                                {
                                    pbnd.side = 2;
                                }
                                else
                                {
                                    pbnd.side = 3;
                                    shift = -1;
                                }
                                index_t jcnst = origin_j - j_lo + shift;
                                index_t istart = origin_i - i_lo;
                                index_t iend = istart + ref_size_i - 1;
                                index_t kstart = origin_k - k_lo;
                                index_t kend = kstart + ref_size_k - 1;
                                for (index_t kidx = kstart; kidx < kend; ++kidx)
                                {
                                    index_t koffset = jcnst*iwidth + kidx*iwidth*jwidth;
                                    for (index_t iidx = istart; iidx < iend; ++iidx)
                                    {
                                        index_t offset = koffset + iidx;
                                        pbnd.m_elems.push_back(offset);
                                        pbnd.m_bface[offset] =
                                            pbnd.side == 2 ?
                                            poly_elems[offset][2] :
                                            poly_elems[offset][3];
                                    }
                                }
                            }
                            else if (ref_size_k == 1 && ref_size_i != 1 &&
                                     ref_size_j != 1)
                            {
                                index_t shift = 0; 
                                if (origin_k == k_lo)
                                {
                                    pbnd.side = 4;
                                }
                                else
                                {
                                    pbnd.side = 5;
                                    shift = -1;
                                }
                                index_t kcnst = origin_k - k_lo + shift;
                                index_t istart = origin_i - i_lo;
                                index_t iend = istart + ref_size_i - 1;
                                index_t jstart = origin_j - j_lo;
                                index_t jend = jstart + ref_size_j - 1;
                                for (index_t jidx = jstart; jidx < jend; ++jidx)
                                {
                                    index_t joffset = jidx*iwidth + kcnst*iwidth*jwidth;
                                    for (index_t iidx = istart; iidx < iend; ++iidx)
                                    {
                                        index_t offset = joffset + iidx;
                                        pbnd.m_elems.push_back(offset);
                                        pbnd.m_bface[offset] =
                                            pbnd.side == 4 ?
                                            poly_elems[offset][4] :
                                            poly_elems[offset][5];
                                    }
                                }
                            }
                            else
                            {
                                pbnd.side = -1;
                            }


                            std::ostringstream nbr_oss;
                            nbr_oss << "domain_" << std::setw(6)
                                    << std::setfill('0') << nbr_id;
                            std::string nbr_name = nbr_oss.str();

                            if (in_parent->has_child(nbr_name))
                            {
                                const Node& nbr_dom =
                                   (*in_parent)[nbr_name];

                                const Node& ntopo =
                                   nbr_dom["topologies"][name];

                                index_t ni_lo = ntopo["elements/origin/i0"].to_index_t();
                                index_t nj_lo = ntopo["elements/origin/j0"].to_index_t();
                                index_t nk_lo = ntopo["elements/origin/k0"].to_index_t();

                                index_t nbr_iwidth =
                                   ntopo["elements/dims/i"].to_index_t();
                                index_t nbr_jwidth =
                                   ntopo["elements/dims/j"].to_index_t();
                                index_t nbr_kwidth =
                                   ntopo["elements/dims/k"].to_index_t();

                                auto& nbr_elems = poly_elems_map[nbr_id];

                                if (pbnd.side >= 0)
                                {
                                    pbnd.m_nbr_rank = par_rank;
                                    pbnd.m_nbr_id = nbr_id;
                                    match_nbr_elems(pbnd, nbr_elems, allfaces_map, in_topo,
                                                    ref_win, nbr_win,
                                                    nbr_iwidth, nbr_jwidth,
                                                    nbr_kwidth,
                                                    ni_lo, nj_lo, nk_lo,
                                                    ratio_i,ratio_j,ratio_k,
                                                    true);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    std::map<index_t, std::map<index_t, std::map<index_t,index_t> > > dom_to_nbr_to_buffidx;
    std::map<index_t, std::map<index_t, std::vector<double> > > dom_to_nbr_to_xbuffer;
    std::map<index_t, std::map<index_t, std::vector<double> > > dom_to_nbr_to_ybuffer;
    std::map<index_t, std::map<index_t, std::vector<double> > > dom_to_nbr_to_zbuffer;

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();
        const Node& in_topo = chld["topologies"][name];

        std::ostringstream win_oss;
        win_oss << "window_" << std::setw(6) << std::setfill('0') << domain_id;
        std::string win_name = win_oss.str();

        const Node* in_parent = chld.parent();

        auto& nbr_to_buffidx = dom_to_nbr_to_buffidx[domain_id];
        auto& nbr_to_xbuffer = dom_to_nbr_to_xbuffer[domain_id];
        auto& nbr_to_ybuffer = dom_to_nbr_to_ybuffer[domain_id];
        auto& nbr_to_zbuffer = dom_to_nbr_to_zbuffer[domain_id];

        if (chld.has_path("adjsets/adjset/groups"))
        {
            const Node& in_groups = chld["adjsets/adjset/groups"];
            NodeConstIterator grp_itr = in_groups.children();
            while(grp_itr.has_next())
            {
                const Node& group = grp_itr.next();

                if (group.has_child("neighbors") && group.has_child("windows"))
                {
                    temp.reset();
                    temp.set_external(DataType(group["neighbors"].dtype().id(), 1),
                                      (void*)group["neighbors"].element_ptr(1));
                    const index_t nbr_id = temp.to_index_t();
                    const Node& in_windows = group["windows"];
                    std::ostringstream nw_oss;
                    nw_oss << "window_" << std::setw(6)
                            << std::setfill('0') << nbr_id;
                    std::string nbr_win_name = nw_oss.str();

                    const Node& ref_win = in_windows[win_name];
                    const Node& nbr_win = in_windows[nbr_win_name];
                    if (nbr_win["level_id"].to_index_t() > ref_win["level_id"].to_index_t())
                    {
                        index_t ratio_i = nbr_win["ratio/i"].to_index_t();
                        index_t ratio_j = nbr_win["ratio/j"].to_index_t();
                        index_t ratio_k = nbr_win["ratio/k"].to_index_t();

                        index_t ref_size_i = ref_win["dims/i"].to_index_t();
                        index_t ref_size_j = ref_win["dims/j"].to_index_t();
                        index_t ref_size_k = ref_win["dims/k"].to_index_t();
                        index_t ref_size = ref_size_i*ref_size_j*ref_size_k;

                        index_t nbr_size_i = nbr_win["dims/i"].to_index_t();
                        index_t nbr_size_j = nbr_win["dims/j"].to_index_t();
                        index_t nbr_size_k = nbr_win["dims/k"].to_index_t();
                        index_t nbr_size = nbr_size_i*nbr_size_j*nbr_size_k;

                        if (nbr_size > ref_size)
                        {
                            std::vector<index_t> vertices;
                            auto& buffidx = nbr_to_buffidx[nbr_id];
                            auto& xbuffer = nbr_to_xbuffer[nbr_id];
                            auto& ybuffer = nbr_to_ybuffer[nbr_id];
                            auto& zbuffer = nbr_to_zbuffer[nbr_id];

                            std::ostringstream nbr_oss;
                            nbr_oss << "domain_" << std::setw(6)
                                    << std::setfill('0') << nbr_id;
                            std::string nbr_name = nbr_oss.str();

                            if (!in_parent->has_child(nbr_name))
                            {
                                detail::PolyBndry& pbnd = poly_bndry_map[domain_id][nbr_id];

                                if (pbnd.side >= 0)
                                {
                                    index_t nbr_rank = group["rank"].to_index_t();
                                    index_t buffer[6];

                                    MPI_Recv(buffer,
                                             6,
                                             MPI_INT64_T,
                                             nbr_rank,
                                             nbr_id,
                                             comm,
                                             MPI_STATUS_IGNORE);

                                    index_t nbr_iwidth = buffer[0];
                                    index_t nbr_jwidth = buffer[1];
                                    index_t nbr_kwidth = buffer[2];
                                    index_t ni_lo = buffer[3];
                                    index_t nj_lo = buffer[4];
                                    index_t nk_lo = buffer[5];

                                    auto& nbr_elems = poly_elems_map[nbr_id];

                                    pbnd.m_nbr_rank = nbr_rank;
                                    pbnd.m_nbr_id = nbr_id;
                                    match_nbr_elems(pbnd, nbr_elems, allfaces_map, in_topo,
                                                    ref_win, nbr_win,
                                                    nbr_iwidth, nbr_jwidth,
                                                    nbr_kwidth,
                                                    ni_lo, nj_lo, nk_lo,
                                                    ratio_i,ratio_j,ratio_k,
                                                    false);
                                    if (nbr_size_i == 1)
                                    {
                                        vertices.resize(nbr_size_j*nbr_size_k);
                                        xbuffer.resize(nbr_size_j*nbr_size_k);
                                        ybuffer.resize(nbr_size_j*nbr_size_k);
                                        zbuffer.resize(nbr_size_j*nbr_size_k);
                                    }
                                    else if (nbr_size_j == 1)
                                    {
                                        vertices.resize(nbr_size_i*nbr_size_k);
                                        xbuffer.resize(nbr_size_i*nbr_size_k);
                                        ybuffer.resize(nbr_size_i*nbr_size_k);
                                        zbuffer.resize(nbr_size_i*nbr_size_k);
                                    }
                                    else
                                    {
                                        vertices.resize(nbr_size_i*nbr_size_j);
                                        xbuffer.resize(nbr_size_i*nbr_size_j);
                                        ybuffer.resize(nbr_size_i*nbr_size_j);
                                        zbuffer.resize(nbr_size_i*nbr_size_j);
                                    }
    
                                    MPI_Recv(&vertices[0],
                                             vertices.size(),
                                             MPI_INT64_T,
                                             nbr_rank,
                                             nbr_id,
                                             comm,
                                             MPI_STATUS_IGNORE);
                                    MPI_Recv(&xbuffer[0],
                                             xbuffer.size(),
                                             MPI_DOUBLE,
                                             nbr_rank,
                                             nbr_id,
                                             comm,
                                             MPI_STATUS_IGNORE);
                                    MPI_Recv(&ybuffer[0],
                                             ybuffer.size(),
                                             MPI_DOUBLE,
                                             nbr_rank,
                                             nbr_id,
                                             comm,
                                             MPI_STATUS_IGNORE);
                                    MPI_Recv(&zbuffer[0],
                                             zbuffer.size(),
                                             MPI_DOUBLE,
                                             nbr_rank,
                                             nbr_id,
                                             comm,
                                             MPI_STATUS_IGNORE);
                                    index_t v = 0;
                                    for (auto vitr = vertices.begin();
                                         vitr != vertices.end(); ++vitr)
                                    {
                                        buffidx[*vitr] = v;
                                        ++v;
                                    }
                                }
                            }
                            else
                            {
                                const Node& nbr_dom =
                                   (*in_parent)[nbr_name];
                                const Node& nbr_coords =
                                   nbr_dom["coordsets/coords"];

                                const Node& ntopo =
                                   nbr_dom["topologies"][name];
                                index_t ni_lo =
                                   ntopo["elements/origin/i0"].to_index_t();
                                index_t nj_lo =
                                   ntopo["elements/origin/j0"].to_index_t();
                                index_t nk_lo =
                                   ntopo["elements/origin/k0"].to_index_t();
                                index_t nbr_iwidth =
                                   ntopo["elements/dims/i"].to_index_t() + 1;
                                index_t nbr_jwidth =
                                   ntopo["elements/dims/j"].to_index_t() + 1;

                                const Node& fcoords =
                                   nbr_coords["values"];
                                const double_array& xarray =
                                   fcoords["x"].as_double_array();
                                const double_array& yarray =
                                   fcoords["y"].as_double_array();
                                const double_array& zarray =
                                   fcoords["z"].as_double_array();

                                index_t origin_i = nbr_win["origin/i"].to_index_t();
                                index_t origin_j = nbr_win["origin/j"].to_index_t();
                                index_t origin_k = nbr_win["origin/k"].to_index_t();

                                index_t istart = origin_i - ni_lo;
                                index_t jstart = origin_j - nj_lo;
                                index_t kstart = origin_k - nk_lo;
                                index_t iend = istart + nbr_size_i;
                                index_t jend = jstart + nbr_size_j;
                                index_t kend = kstart + nbr_size_k;

                                for (index_t kidx = kstart; kidx < kend; ++kidx)
                                {
                                    index_t koffset = kidx*nbr_iwidth*nbr_jwidth;
                                    for (index_t jidx = jstart; jidx < jend; ++jidx)
                                    {
                                        index_t joffset = jidx*nbr_iwidth;
                                        for (index_t iidx = istart; iidx < iend; ++iidx)
                                        {
                                            index_t offset = koffset+joffset+iidx;
                                            index_t new_idx = xbuffer.size();
                                            buffidx[offset] = new_idx;
                                            xbuffer.push_back(xarray[offset]);
                                            ybuffer.push_back(yarray[offset]);
                                            zbuffer.push_back(zarray[offset]);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    std::map<index_t, std::map<index_t, std::map<index_t,index_t> > > dom_to_nbr_to_sharedmap;

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        const Node& dom_coords = chld["coordsets/coords"];

        const double_array& ref_xarray =
           dom_coords["values/x"].as_double_array();
        const double_array& ref_yarray =
           dom_coords["values/y"].as_double_array();
        const double_array& ref_zarray =
           dom_coords["values/z"].as_double_array();

        Node& out_coords = dest[domain_name]["coordsets/coords"];

        std::vector<double> out_xvec;
        std::vector<double> out_yvec;
        std::vector<double> out_zvec;
        if (dom_coords["type"].as_string() == "uniform")
        {
            Node tmp_coords;
            blueprint::mesh::coordset::uniform::to_explicit(dom_coords, tmp_coords);
            const Node& tmp_x = tmp_coords["values/x"];
            const Node& tmp_y = tmp_coords["values/y"];
            const Node& tmp_z = tmp_coords["values/z"];
            const double* tmp_x_ptr = static_cast< const double*>(tmp_x.data_ptr());
            const double* tmp_y_ptr = static_cast< const double*>(tmp_y.data_ptr());
            const double* tmp_z_ptr = static_cast< const double*>(tmp_z.data_ptr());
            index_t num_coords = tmp_x.dtype().number_of_elements();
            out_xvec.insert(out_xvec.end(), tmp_x_ptr, tmp_x_ptr + num_coords);
            out_yvec.insert(out_yvec.end(), tmp_y_ptr, tmp_y_ptr + num_coords);
            out_zvec.insert(out_zvec.end(), tmp_z_ptr, tmp_z_ptr + num_coords);
            out_coords["type"] = "explicit"; 
        }
        else
        {
            out_coords["type"] = dom_coords["type"];
            const double* tmp_x_ptr = static_cast< const double*>(ref_xarray.data_ptr());
            const double* tmp_y_ptr = static_cast< const double*>(ref_yarray.data_ptr());
            const double* tmp_z_ptr = static_cast< const double*>(ref_zarray.data_ptr());

            index_t num_coords = ref_xarray.dtype().number_of_elements();
            out_xvec.insert(out_xvec.end(), tmp_x_ptr, tmp_x_ptr + num_coords);
            out_yvec.insert(out_yvec.end(), tmp_y_ptr, tmp_y_ptr + num_coords);
            out_zvec.insert(out_zvec.end(), tmp_z_ptr, tmp_z_ptr + num_coords);
        }


        auto& poly_elems = poly_elems_map[domain_id];
        auto& new_vertices = new_vert_map[domain_id];
        auto& new_subelems = new_face_map[domain_id];
        auto& allfaces = allfaces_map[domain_id];

        auto& nbr_to_sharedmap = dom_to_nbr_to_sharedmap[domain_id];
        auto& nbr_to_buffidx = dom_to_nbr_to_buffidx[domain_id];
        auto& nbr_to_xbuffer = dom_to_nbr_to_xbuffer[domain_id];
        auto& nbr_to_ybuffer = dom_to_nbr_to_ybuffer[domain_id];
        auto& nbr_to_zbuffer = dom_to_nbr_to_zbuffer[domain_id];

        std::set<index_t> elems_on_bdry;
        std::set<index_t> multi_nbrs;

        if (poly_bndry_map.find(domain_id) != poly_bndry_map.end())
        {
            std::map<index_t, std::map<index_t, size_t> > elem_to_new_faces;

            //std::map<index_t, detail::PolyBndry> bndries
            auto& bndries = poly_bndry_map[domain_id];
            for (auto bitr = bndries.begin(); bitr != bndries.end(); ++bitr)
            {
                //One detail::PolyBndry for each fine neighbor domain
                detail::PolyBndry& pbnd = bitr->second;
                index_t nbr_id = pbnd.m_nbr_id; //domain id of nbr

                auto& sharedmap = nbr_to_sharedmap[nbr_id];
                auto& buffidx = nbr_to_buffidx[nbr_id];
                auto& xbuffer = nbr_to_xbuffer[nbr_id];
                auto& ybuffer = nbr_to_ybuffer[nbr_id];
                auto& zbuffer = nbr_to_zbuffer[nbr_id];

                index_t orig_num_vertices = out_xvec.size();

                std::map<index_t, std::map<index_t, std::vector<index_t> > >fv_map;

                auto& nbr_elems = pbnd.m_nbr_elems;
                for (auto eitr = nbr_elems.begin(); eitr != nbr_elems.end(); ++eitr) 
                {
                    //offset for a single domain elem
                    index_t ref_offset = eitr->first;

                    auto& num_new_faces = elem_to_new_faces[ref_offset];
                    if (num_new_faces.find(pbnd.side) == num_new_faces.end())
                    {
                        num_new_faces[pbnd.side] = 0;
                    }

                    //Holds neighbor elem offsets
                    std::vector<index_t>& nbrs = eitr->second;
                    size_t num_nbrs = nbrs.size();
                    for (size_t ni = 0; ni < num_nbrs; ++ni)
                    {
                        index_t nbr_elem = nbrs[ni];

                        //nbr_face is subelem offset for the face of
                        //nbr_elem touching the boundary
                        index_t nbr_face = pbnd.m_nbr_faces[ref_offset][nbr_elem].m_face_id;
                        //face_subelem holds the vertices for the nbr_face
                        auto& face_subelem = pbnd.m_nbr_faces[ref_offset][nbr_elem].m_fine_subelem;

                        //subelem at ref/nbr interface
                        fv_map[ref_offset][nbr_face] = face_subelem;
                    }
                }

                std::map<index_t, std::set<index_t> > new_nbr_vertices;

                //fv_map maps a coarse subelem to a vector of its
                //fine subelems;
                for (auto fitr = fv_map.begin(); fitr != fv_map.end(); ++fitr)
                {
                    index_t ref_offset = fitr->first;
                    bputils::connectivity::ElemType& ref_elem = poly_elems[ref_offset];
                    index_t ref_face = ref_elem[pbnd.side];
                    std::vector<index_t>& ref_subelem = allfaces[ref_face];

                    auto& new_nbr_verts = new_nbr_vertices[ref_offset];
                    std::map<index_t, index_t> face_verts;

                    auto nbrs = fitr->second;
                    std::set<index_t> sh_verts;
                    std::set<index_t> others;

                    // This loop causes sh_verts to be filled with the
                    // vertices that only exist once in the neighbor
                    // subelems.  Those vertices are the ones shared by
                    // the reference subelem.
                    for (auto nitr = nbrs.begin(); nitr != nbrs.end(); ++nitr)
                    {
                        std::vector<index_t>& nbr_subelem = nitr->second;
                        for (auto nv = nbr_subelem.begin(); nv != nbr_subelem.end(); ++nv)
                        {
                            index_t nvert = *nv;
                            if (sh_verts.find(nvert) == sh_verts.end())
                            {
                                if (others.find(nvert) == others.end())
                                {
                                    sh_verts.insert(nvert);
                                }
                                else
                                {
                                    ++face_verts[nvert];
                                } 
                            }
                            else
                            {
                                sh_verts.erase(nvert);
                                others.insert(nvert);
                                face_verts[nvert] = 1;
                            }
                        }
                    }
                    for (auto fv = face_verts.begin(); fv != face_verts.end();
                         ++fv)
                    {
                        if (fv->second == 1)
                        {
                            new_nbr_verts.insert(fv->first);
                        }
                    }

                    double eps = sqrt(std::numeric_limits<double>::epsilon());

                    // Determine which reference vertex is shared with
                    // each neighbor vertex.
                    for (auto rv = ref_subelem.begin(); rv != ref_subelem.end(); ++rv)
                    {
                        double min_dist_sqr = std::numeric_limits<double>::max();
                        index_t shared_vert = -1;
                        for (auto sv = sh_verts.begin(); sv != sh_verts.end();
                             ++sv)
                        {
                            index_t nvert = *sv; 

                            index_t buf_offset = buffidx[nvert];
                            double nbr_x = xbuffer[buf_offset];
                            double nbr_y = ybuffer[buf_offset];
                            double nbr_z = zbuffer[buf_offset];

                            double xdiff = nbr_x-ref_xarray[*rv];
                            double ydiff = nbr_y-ref_yarray[*rv];
                            double zdiff = nbr_z-ref_zarray[*rv];

                            double dist_sqr = xdiff*xdiff + ydiff*ydiff + 
                                              zdiff*zdiff;

                            if (dist_sqr < min_dist_sqr)
                            {
                                min_dist_sqr = dist_sqr;
                                shared_vert = nvert;
                            }
                        }

                        if (min_dist_sqr < eps)
                        {
                            sharedmap[shared_vert] = *rv;
                            sh_verts.erase(shared_vert);
                        }
                    }
                }

                index_t num_vertices = out_xvec.size();

                //Replace the coarse subelem with new fine subelems
                for (auto eitr = nbr_elems.begin(); eitr != nbr_elems.end(); ++eitr)
                {
                    index_t ref_offset = eitr->first;
                    auto& ref_elem = poly_elems[ref_offset];
                    auto& new_nbr_verts = new_nbr_vertices[ref_offset];
                    auto& new_verts = new_vertices[ref_offset];

                    index_t ref_face = ref_elem[pbnd.side];

                    auto& new_subs = new_subelems[ref_offset];

                    auto& nbr_subelems = fv_map[ref_offset];

                    auto& num_added_faces =
                        elem_to_new_faces[ref_offset][pbnd.side];

                    if (elems_on_bdry.find(ref_offset) == elems_on_bdry.end())
                    {
                        elems_on_bdry.insert(ref_offset);
                    }
                    else
                    {
                        multi_nbrs.insert(ref_offset);
                    }

                    // Set to true if the current neighbor domain
                    // has faces that cover only part of the current coarse
                    // face.  Another neighbor domain will provide faces
                    // to cover the remainder, and we need to keep track
                    // of all new vertices added. 
                    bool partial_nbr = false;
                    if (nbr_subelems.size() != pbnd.m_nbrs_per_face)
                    {
                        partial_nbr = true;
                    }

                    index_t last_added_face = allfaces.rbegin()->first;
                    for (auto nb = nbr_subelems.begin();
                         nb != nbr_subelems.end(); ++nb)
                    {
                        std::vector<index_t> new_face;
                        auto& n_subelem = nb->second;

                        for (unsigned int v = 0; v < n_subelem.size(); ++v)
                        {
                            index_t n_vtx = n_subelem[v];
                            if (sharedmap.find(n_vtx) == sharedmap.end())
                            {
                                new_face.push_back(num_vertices);
                                sharedmap[n_vtx] = num_vertices;

                                ++num_vertices;

                                index_t buf_offset = buffidx[n_vtx];
                                out_xvec.push_back(xbuffer[buf_offset]); 
                                out_yvec.push_back(ybuffer[buf_offset]); 
                                out_zvec.push_back(zbuffer[buf_offset]);
                                if (partial_nbr)
                                {
                                    new_verts.insert(new_face.back());
                                }
                            }
                            else
                            {
                                new_face.push_back(sharedmap[n_vtx]);
                                if (partial_nbr &&
                                    new_face.back() > orig_num_vertices)
                                {
                                    new_verts.insert(new_face.back());
                                }
                            }
                            if (!partial_nbr &&
                                new_nbr_verts.find(n_vtx) !=
                                new_nbr_verts.end())
                            {   
                                new_verts.insert(new_face.back());
                            }
                        }
                        ++num_added_faces;
                        ++last_added_face;
                        allfaces[last_added_face] = new_face;
                        ref_elem.push_back(last_added_face);
                        new_subs.insert(last_added_face);
                    }

                    if (num_added_faces == pbnd.m_nbrs_per_face)
                    {
                        allfaces[ref_face] = allfaces[last_added_face];
                        allfaces.erase(last_added_face);
                        ref_elem.pop_back();
                        new_subs.erase(last_added_face);
                        new_subs.insert(ref_face);
                    }
                }
            }
        }

        out_coords["values/x"].set(out_xvec);
        out_coords["values/y"].set(out_yvec);
        out_coords["values/z"].set(out_zvec);
        const double_array& out_xarray =
           out_coords["values/x"].as_double_array();
        const double_array& out_yarray =
           out_coords["values/y"].as_double_array();
        const double_array& out_zarray =
           out_coords["values/z"].as_double_array();

        // Elements that had vertices contributed by multiple neighbor
        // domains need a fix-up step.
        for (auto mn = multi_nbrs.begin(); mn != multi_nbrs.end(); ++mn)
        {
            const index_t& offset = *mn;
            fix_duplicated_vertices(new_vertices[offset], poly_elems[offset],
                                    allfaces, out_xarray, out_yarray,
                                    out_zarray);
        }
    }

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        const Node& in_topo = chld["topologies"][name];

        index_t iwidth = in_topo["elements/dims/i"].to_index_t();
        index_t jwidth = in_topo["elements/dims/j"].to_index_t();
        index_t kwidth = in_topo["elements/dims/k"].to_index_t();

        index_t istride = 1;
        index_t jstride = iwidth+1;
        index_t kstride = (iwidth+1)*(jwidth+1);

        const auto& ratio = nbr_ratio[domain_id];

        Node& out_coords = dest[domain_name]["coordsets/coords"];

        const double_array& xarray =
           out_coords["values/x"].as_double_array();
        const double_array& yarray =
           out_coords["values/y"].as_double_array();
        const double_array& zarray =
           out_coords["values/z"].as_double_array();

        auto& poly_elems = poly_elems_map[domain_id];
        auto& new_vertices = new_vert_map[domain_id];
        auto& new_subelems = new_face_map[domain_id];
        auto& allfaces = allfaces_map[domain_id];

        index_t elemsize = iwidth*jwidth*kwidth;

        for (index_t elem = 0; elem < elemsize; ++elem)
        {
            auto& poly_elem = poly_elems[elem];

            //Unchanged elems have 6 sides, no need to do more
            if (poly_elem.size() > 6)
            {
                auto& new_faces = new_subelems[elem];

                auto& new_verts = new_vertices[elem];

                for (auto pi = poly_elem.begin(); pi != poly_elem.end();
                     ++pi)
                {
                    index_t pface = *pi;
                    //only if "pface" is an old (coarse) subelem 
                    if (new_faces.find(pface) == new_faces.end())
                    {
                        auto& subelem = allfaces[pface];
                        if (subelem.size() > 4)
                        {
                            //This subelem has already added new vertices
                            continue;
                        }

                        //new subelems that are adjacent to pface.
                        std::set<index_t> edge_verts;
                        for (auto vi = subelem.begin(); vi != subelem.end();
                             ++vi)
                        {
                            for (auto si = new_faces.begin();
                                 si != new_faces.end(); ++si)
                            {
                                auto& nface = allfaces[*si];
                                for (auto ni = nface.begin();
                                     ni != nface.end(); ++ni)
                                {
                                    if (*ni == *vi)
                                    {
                                        edge_verts.insert(*vi);
                                    }
                                }
                            }
                        }

                        if (edge_verts.empty())
                        {
                            continue;
                        }

                        
                        size_t num_edges;
                        if (edge_verts.size() == 4)
                        {
                            //Special case when all 4 vertices of subelem
                            //are selected.  There may be only 3 edges that
                            //get new vertices but we have to check them all.
                            num_edges = edge_verts.size();
                        }
                        else
                        {
                            num_edges = edge_verts.size() - 1;
                        }

                        size_t edge_count = 0;
                        std::vector<std::vector<index_t> > edges(num_edges);
 
                        for (auto vi = subelem.begin(); vi != subelem.end();
                             ++vi)
                        {
                            if (edge_count == num_edges)
                            {
                                break;
                            }
                            auto next = vi + 1;
                            if (next == subelem.end())
                            {
                                next = subelem.begin();
                            }
                            if (edge_verts.find(*vi) != edge_verts.end() &&
                                edge_verts.find(*next) != edge_verts.end())
                            {
                                edges[edge_count].push_back(*vi);
                                edges[edge_count].push_back(*next);
                                ++edge_count;
                            }
                        }
               

                        //The edges are going to get more vertices.
                        //Figure out which of the "new verts" fit on these
                        //edges.

                        for (auto ei = edges.begin(); ei != edges.end();
                             ++ei)
                        {
                            auto this_edge = *ei;

                            index_t stride =
                                std::abs(this_edge[1]-this_edge[0]);

                            index_t edge_ratio;
                            if (stride == istride)
                            {
                                edge_ratio = ratio[0]; 
                            }
                            else if (stride == jstride)
                            {
                                edge_ratio = ratio[1];
                            } 
                            else
                            {
                                (void)kstride;
                                assert(stride == kstride);
                                edge_ratio = ratio[2];
                            }

                            //Test each new_vert point (xn,yn,zn) to see
                            //if it's colinear with (x0,y0,z0) and (x1,y1,z1).
                            //
                            //We need something better than these
                            //epsilon-based floating point comparisons
                            double x0 = xarray[this_edge[0]];
                            double y0 = yarray[this_edge[0]];
                            double z0 = zarray[this_edge[0]];
                            double x1 = xarray[this_edge[1]];
                            double y1 = yarray[this_edge[1]];
                            double z1 = zarray[this_edge[1]];

                            double eps = sqrt(std::numeric_limits<double>::epsilon());
                            double xedge = x1-x0+eps;
                            double yedge = y1-y0+eps;
                            double zedge = z1-z0+eps;

                            std::list<index_t> add_verts;
                            std::multimap<double,index_t> test_verts;
                            size_t verts_needed =
                                static_cast<size_t>(edge_ratio-1);
                            for (auto nv = new_verts.begin(); nv != new_verts.end();
                                 ++nv)
                            {
                                index_t nvert = *nv;
                                double xn = xarray[nvert];
                                double yn = yarray[nvert];
                                double zn = zarray[nvert];
                                double xnedge = (xn-x0)*(xn-x0) > eps ? xn-x0 : 0.0;
                                double ynedge = (yn-y0)*(yn-y0) > eps ? yn-y0 : 0.0;
                                double znedge = (zn-z0)*(zn-z0) > eps ? zn-z0 : 0.0;
                                double edgesum = xnedge+ynedge+znedge;

                                double xlam = xnedge/xedge;
                                double ylam = ynedge/yedge;
                                double zlam = znedge/zedge;
                                double lam = (xnedge+ynedge+znedge) /
                                              (xedge+yedge+zedge);
                                double testsum = 0.0;
                                if (xlam*xlam > eps)
                                {
                                    testsum += (xlam-lam)*(xlam-lam);
                                }
                                if (ylam*ylam > eps)
                                {
                                    testsum += (ylam-lam)*(ylam-lam);
                                }
                                if (zlam*zlam > eps)
                                {
                                    testsum += (zlam-lam)*(zlam-lam);
                                }
                                if (testsum > eps && edgesum/testsum < eps)
                                {
                                    continue;
                                }
                                else
                                {
                                    test_verts.emplace(testsum, nvert);
                                }
                            }

                            assert(test_verts.size() >= verts_needed ||
                                   num_edges == 4);

                            for (auto tv = test_verts.begin();
                                 tv != test_verts.end(); ++tv)
                            {
                                add_verts.push_back(tv->second);
                                if (add_verts.size() == verts_needed)
                                {
                                    break; 
                                }
                            }

                            if (add_verts.size() != 1)
                            {
                                std::multimap<double,index_t> map_verts;

                                std::list<index_t> tmp_list;
                                tmp_list.swap(add_verts);
                                for (auto av = tmp_list.begin();
                                     av != tmp_list.end(); ++av)
                                {
                                    double xa = xarray[*av];
                                    double ya = yarray[*av];
                                    double za = zarray[*av];

                                    double dstsq = (xa-x0)*(xa-x0) +
                                                   (ya-y0)*(ya-y0) +
                                                   (za-z0)*(za-z0);
                                    map_verts.emplace(dstsq, *av);
                                }
                                for (auto mv = map_verts.begin();
                                     mv != map_verts.end(); ++mv) 
                                {
                                    add_verts.push_back(mv->second);
                                    new_verts.erase(mv->second);
                                }
                            }
                            else
                            {
                                new_verts.erase(add_verts.front());
                            }

                            if (this_edge[0] == subelem.back())
                            {
                                subelem.insert(subelem.end(),
                                    add_verts.begin(), add_verts.end());
                            }
                            else
                            {
                                for (auto vi = subelem.begin(); vi != subelem.end();
                                     ++vi)
                                {
                                    if (this_edge[0] == *vi)
                                    {
                                        subelem.insert(vi+1,
                                            add_verts.begin(), add_verts.end());
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        const Node& in_topo = chld["topologies"][name];

        index_t iwidth = in_topo["elements/dims/i"].to_index_t();
        index_t jwidth = in_topo["elements/dims/j"].to_index_t();
        index_t kwidth = in_topo["elements/dims/k"].to_index_t();

        auto& poly_elems = poly_elems_map[domain_id];
        auto& allfaces = allfaces_map[domain_id];

        index_t elemsize = iwidth*jwidth*kwidth;

        std::vector<index_t>& e_connect = elem_connect[domain_id];
        std::vector<index_t>& e_sizes = elem_sizes[domain_id];
        std::vector<index_t>& e_offsets = elem_offsets[domain_id];
        std::vector<index_t>& sub_connect = subelem_connect[domain_id];
        std::vector<index_t>& sub_sizes = subelem_sizes[domain_id];
        std::vector<index_t>& sub_offsets = subelem_offsets[domain_id];
        index_t elem_offset_sum = 0;
        index_t subelem_offset_sum = 0;
        for (index_t elem = 0; elem < elemsize; ++elem)
        {
            auto& poly_elem = poly_elems[elem];
            e_connect.insert(e_connect.end(), poly_elem.begin(), poly_elem.end());
            e_sizes.push_back(poly_elem.size());
            e_offsets.push_back(elem_offset_sum);
            elem_offset_sum += e_sizes.back();
        }
        for (auto if_itr = allfaces.begin(); if_itr != allfaces.end(); ++if_itr)
        {
            auto& if_elem = if_itr->second;
            sub_connect.insert(sub_connect.end(), if_elem.begin(), if_elem.end());
            sub_sizes.push_back(if_elem.size());
            sub_offsets.push_back(subelem_offset_sum);
            subelem_offset_sum += sub_sizes.back();
        }
    }

    itr = n.children();
    while(itr.has_next())
    {
        const Node& chld = itr.next();
        std::string domain_name = itr.name();

        index_t domain_id = chld["state/domain_id"].to_index_t();

        std::vector<index_t>& e_connect = elem_connect[domain_id];
        std::vector<index_t>& e_sizes = elem_sizes[domain_id];
        std::vector<index_t>& e_offsets = elem_offsets[domain_id];
        std::vector<index_t>& sub_connect = subelem_connect[domain_id];
        std::vector<index_t>& sub_sizes = subelem_sizes[domain_id];
        std::vector<index_t>& sub_offsets = subelem_offsets[domain_id];

        Node& topo = dest[domain_name]["topologies"][name];
        const Node& in_topo = chld["topologies"][name];

        topo["coordset"] = in_topo["coordset"];

        topo["type"] = "unstructured";
        topo["elements/shape"] = "polyhedral";
        topo["elements/shape"].set_string("polyhedral");
        topo["elements/connectivity"].set(e_connect);
        topo["elements/sizes"].set(e_sizes);
        topo["elements/offsets"].set(e_offsets);
        topo["subelements/shape"].set_string("polygonal");
        topo["subelements/connectivity"].set(sub_connect);
        topo["subelements/sizes"].set(sub_sizes);
        topo["subelements/offsets"].set(sub_offsets);

    }
}

//-----------------------------------------------------------------------------
void
generate_points(conduit::Node &mesh,
                const std::string &src_adjset_name,
                const std::string &dst_adjset_name,
                const std::string &dst_topo_name,
                conduit::Node &s2dmap,
                conduit::Node &d2smap,
                MPI_Comm comm)
{
    conduit::blueprint::mpi::mesh::utils::query::MatchQuery query(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);
    conduit::blueprint::mesh::generate_points(mesh,
                                              src_adjset_name,
                                              dst_adjset_name,
                                              dst_topo_name,
                                              s2dmap,
                                              d2smap,
                                              query,
                                              mic);
}


//-----------------------------------------------------------------------------
void
generate_lines(conduit::Node &mesh,
               const std::string &src_adjset_name,
               const std::string &dst_adjset_name,
               const std::string &dst_topo_name,
               conduit::Node &s2dmap,
               conduit::Node &d2smap,
               MPI_Comm comm)
{
    conduit::blueprint::mpi::mesh::utils::query::MatchQuery query(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);
    conduit::blueprint::mesh::generate_lines(mesh,
                                             src_adjset_name,
                                             dst_adjset_name,
                                             dst_topo_name,
                                             s2dmap,
                                             d2smap,
                                             query,
                                             mic);
}


//-----------------------------------------------------------------------------
void
generate_faces(conduit::Node &mesh,
               const std::string& src_adjset_name,
               const std::string& dst_adjset_name,
               const std::string& dst_topo_name,
               conduit::Node& s2dmap,
               conduit::Node& d2smap,
               MPI_Comm comm)
{
    conduit::blueprint::mpi::mesh::utils::query::MatchQuery query(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);
    conduit::blueprint::mesh::generate_faces(mesh,
                                             src_adjset_name,
                                             dst_adjset_name,
                                             dst_topo_name,
                                             s2dmap,
                                             d2smap,
                                             query,
                                             mic);
}


//-----------------------------------------------------------------------------
void
generate_centroids(conduit::Node& mesh,
                   const std::string& src_adjset_name,
                   const std::string& dst_adjset_name,
                   const std::string& dst_topo_name,
                   const std::string& dst_cset_name,
                   conduit::Node& s2dmap,
                   conduit::Node& d2smap,
                   MPI_Comm comm)
{
    conduit::blueprint::mpi::mesh::utils::query::PointQuery Q(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);

    conduit::blueprint::mesh::generate_centroids(mesh,
                                                 src_adjset_name,
                                                 dst_adjset_name,
                                                 dst_topo_name,
                                                 dst_cset_name,
                                                 s2dmap,
                                                 d2smap,
                                                 Q,
                                                 mic);
}


//-----------------------------------------------------------------------------
void
generate_sides(conduit::Node& mesh,
               const std::string& src_adjset_name,
               const std::string& dst_adjset_name,
               const std::string& dst_topo_name,
               const std::string& dst_cset_name,
               conduit::Node& s2dmap,
               conduit::Node& d2smap,
               MPI_Comm comm)
{
    conduit::blueprint::mpi::mesh::utils::query::PointQuery Q(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);

    conduit::blueprint::mesh::generate_sides(mesh,
                                             src_adjset_name,
                                             dst_adjset_name,
                                             dst_topo_name,
                                             dst_cset_name,
                                             s2dmap,
                                             d2smap,
                                             Q,
                                             mic);

}

//-----------------------------------------------------------------------------
void
generate_corners(conduit::Node& mesh,
                 const std::string& src_adjset_name,
                 const std::string& dst_adjset_name,
                 const std::string& dst_topo_name,
                 const std::string& dst_cset_name,
                 conduit::Node& s2dmap,
                 conduit::Node& d2smap,
                 MPI_Comm comm)
{
    // Make a MPI-aware query object that will be used to determine whether
    // points actually exist in a neighbor domain. We can pass NullPointQuery
    // to get the old behavior.
    conduit::blueprint::mpi::mesh::utils::query::PointQuery Q(mesh, comm);
    conduit::blueprint::mpi::mesh::utils::topology::MeshInfoCollection mic(comm);

    conduit::blueprint::mesh::generate_corners(mesh,
                                               src_adjset_name,
                                               dst_adjset_name,
                                               dst_topo_name,
                                               dst_cset_name,
                                               s2dmap,
                                               d2smap,
                                               Q,
                                               mic);
}

//-------------------------------------------------------------------------
void
flatten(const conduit::Node &mesh, const conduit::Node &options,
    conduit::Node &output, MPI_Comm comm)
{
    output.reset();

    ParallelMeshFlattener do_flatten(comm);
    do_flatten.set_options(options);
    do_flatten.execute(mesh, output);
}

//-------------------------------------------------------------------------
//
// recalculate domain ids so that we are consistant.
// Assumes that domains are valid
//
void generate_domain_ids(conduit::Node &domains,
                         MPI_Comm mpi_comm)
{
  int num_domains = (int)domains.number_of_children();

  int domain_offset = 0;

  int comm_size = 1;
  int rank = 0;

  MPI_Comm_rank(mpi_comm,&rank);
  MPI_Comm_size(mpi_comm, &comm_size);
  int *domains_per_rank = new int[comm_size];

  MPI_Allgather(&num_domains, 1, MPI_INT, domains_per_rank, 1, MPI_INT, mpi_comm);

  for(int i = 0; i < rank; ++i)
  {
    domain_offset += domains_per_rank[i];
  }
  delete[] domains_per_rank;

  for(int i = 0; i < num_domains; ++i)
  {
    conduit::Node &dom = domains.child(i);
    dom["state/domain_id"] = domain_offset + i;
  }
}

//-----------------------------------------------------------------------------
}
//-----------------------------------------------------------------------------
// -- end conduit::blueprint::mpi::mesh --
//-----------------------------------------------------------------------------


}
//-----------------------------------------------------------------------------
// -- end conduit::blueprint::mpi --
//-----------------------------------------------------------------------------


}
//-----------------------------------------------------------------------------
// -- end conduit::blueprint --
//-----------------------------------------------------------------------------

}
//-----------------------------------------------------------------------------
// -- end conduit:: --
//-----------------------------------------------------------------------------
