// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: t_blueprint_mpi_mesh_polytopal.cpp
///
//-----------------------------------------------------------------------------

#include "conduit.hpp"
#include "conduit_relay_io.hpp"
#include "conduit_blueprint.hpp"
#include "conduit_blueprint_mpi.hpp"
#include "conduit_relay_mpi_io_blueprint.hpp"
#include <algorithm>
#include <vector>
#include <string>
#include "gtest/gtest.h"

using namespace conduit;

/// Transform Tests ///

// These tests do a polytopal transformation of structured AMR meshes into
// a polygonal 2D mesh or a polyhedral 3D mesh.  The 2D mesh has two domains
// and looks like this, with domain 0 being a coarse domain and domain 1
// being a fine domain refined by a ratio of 2 in each dimension
//
//  _____________________________________________
//  |    |    |    |    |__|__|__|__|__|__|__|__|
//  |____|____|____|____|__|__|__|__|__|__|__|__|
//  |    |    |    |    |__|__|__|__|__|__|__|__|
//  |____|____|____|____|__|__|__|__|__|__|__|__|
//  |    |    |    |    |__|__|__|__|__|__|__|__|
//  |____|____|____|____|__|__|__|__|__|__|__|__|
//  |    |    |    |    |__|__|__|__|__|__|__|__|
//  |____|____|____|____|__|__|__|__|__|__|__|__|
//
//        domain 0              domain 1
//
//  The 3D version of the mesh is like the above but also extended to a width
//  of 4 coarse zones in in the k dimension.

void test_polytopal_create_coarse_domain_2d(Node& domain)
{
    domain["state/domain_id"] = 0;
    domain["state/level_id"] = 0;

    std::vector<double> xcoords;
    for (int i = 0; i < 5; ++i)
    {
        xcoords.push_back(0.0);
        xcoords.push_back(0.25);
        xcoords.push_back(0.5);
        xcoords.push_back(0.75);
        xcoords.push_back(1.0);
    }
    std::vector<double> ycoords;
    double yval = 0.0;
    for (int i = 0; i < 5; ++i)
    {
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        yval += 0.25;
    }

    Node& coords = domain["coordsets/coords"];
    coords["type"] = "explicit";
    coords["values/x"].set(xcoords);
    coords["values/y"].set(ycoords);


    Node& topo = domain["topologies/topo"];
    topo["coordset"] = "coords";
    topo["type"] = "structured";

    topo["elements/origin/i0"] = 0;
    topo["elements/origin/j0"] = 0;
    topo["elements/dims/i"] = 4;
    topo["elements/dims/j"] = 4;

    // Set up an element-centered field
    Node& elt_field = domain["fields/elt_field"];
    elt_field["association"] = "element";
    elt_field["topology"] = "topo";

    std::vector<double> vals(16, 0.5);
    elt_field["values"].set(vals);

    // Set up vertex fields xpos and ypos which will hold the x and y
    // coordinate positions.  These are redundant to the coordinate positions
    // held in the coordset, and will be used to test that the transformation
    // of vertex fields matches the transformation of coordsets.
    Node& xpos = domain["fields/xpos"];
    xpos["association"] = "vertex";
    xpos["topology"] = "topo";
    xpos["values"].set(xcoords);

    Node& ypos = domain["fields/ypos"];
    ypos["association"] = "vertex";
    ypos["topology"] = "topo";
    ypos["values"].set(ycoords);

    Node& adjset = domain["adjsets/adjset"];
    adjset["association"] =  "vertex";
    adjset["topology"] =  "topo";

    Node& group = adjset["groups/group_000001"];
    std::vector<int> nbrs(2);
    nbrs[0] = 0;
    nbrs[1] = 1;
    group["neighbors"].set(nbrs);
    group["rank"] = 1;

    group["windows/window_000000/level_id"] = 0;
    group["windows/window_000000/origin/i"] = 4;
    group["windows/window_000000/origin/j"] = 0;
    group["windows/window_000000/dims/i"] = 1;
    group["windows/window_000000/dims/j"] = 5;
    group["windows/window_000000/ratio/i"] = 2;
    group["windows/window_000000/ratio/j"] = 2;
    group["windows/window_000001/level_id"] = 1;
    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/dims/i"] = 1;
    group["windows/window_000001/dims/j"] = 9;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
}

void test_polytopal_create_coarse_domain_3d(Node& domain)
{
    domain["state/domain_id"] = 0;
    domain["state/level_id"] = 0;

    std::vector<double> xcoords;
    for (int k = 0; k < 5; ++k)
    {
        for (int j = 0; j < 5; ++j)
        {
            xcoords.push_back(0.0);
            xcoords.push_back(0.25);
            xcoords.push_back(0.5);
            xcoords.push_back(0.75);
            xcoords.push_back(1.0);
        }
    }

    std::vector<double> ycoords;
    double yval = 0.0;
    for (int k = 0; k < 5; ++k)
    {
        for (int j = 0; j < 5; ++j)
        {
            for (int i = 0; i < 5; ++i)
            {
                ycoords.push_back(yval);
            }
            yval += 0.25;
        }
    }

    std::vector<double> zcoords;
    double zval = 0.0;
    for (int k = 0; k < 5; ++k)
    {
        for (int j = 0; j < 5; ++j)
        {
            for (int i = 0; i < 5; ++i)
            {
                zcoords.push_back(zval);
            }
        }
        zval += 0.25;
    }

    Node& coords = domain["coordsets/coords"];
    coords["type"] = "explicit";
    coords["values/x"].set(xcoords);
    coords["values/y"].set(ycoords);
    coords["values/z"].set(zcoords);


    Node& topo = domain["topologies/topo"];
    topo["coordset"] = "coords";
    topo["type"] = "structured";

    topo["elements/origin/i0"] = 0;
    topo["elements/origin/j0"] = 0;
    topo["elements/origin/k0"] = 0;
    topo["elements/dims/i"] = 4;
    topo["elements/dims/j"] = 4;
    topo["elements/dims/k"] = 4;

    //Set up an element-centered field
    Node& elt_field = domain["fields/elt_field"];
    elt_field["association"] = "element";
    elt_field["topology"] = "topo";

    std::vector<double> vals(64, 0.5);
    elt_field["values"].set(vals);

    Node& adjset = domain["adjsets/adjset"];
    adjset["association"] =  "vertex";
    adjset["topology"] =  "topo";

    Node& group = adjset["groups/group_000001"];
    std::vector<int> nbrs(2);
    nbrs[0] = 0;
    nbrs[1] = 1;
    group["neighbors"].set(nbrs);
    group["rank"] = 1;

    group["windows/window_000000/level_id"] = 0;
    group["windows/window_000000/origin/i"] = 4;
    group["windows/window_000000/origin/j"] = 0;
    group["windows/window_000000/origin/k"] = 0;
    group["windows/window_000000/dims/i"] = 1;
    group["windows/window_000000/dims/j"] = 5;
    group["windows/window_000000/dims/k"] = 5;
    group["windows/window_000000/ratio/i"] = 2;
    group["windows/window_000000/ratio/j"] = 2;
    group["windows/window_000000/ratio/k"] = 2;
    group["windows/window_000001/level_id"] = 1;
    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/origin/k"] = 0;
    group["windows/window_000001/dims/i"] = 1;
    group["windows/window_000001/dims/j"] = 9;
    group["windows/window_000001/dims/k"] = 9;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
    group["windows/window_000001/ratio/k"] = 2;
}

void test_polytopal_create_fine_domain_2d(Node& domain)
{
    domain["state/domain_id"] = 1;
    domain["state/level_id"] = 1;

    std::vector<double> xcoords;
    for (int i = 0; i < 9; ++i)
    {
        xcoords.push_back(1.0);
        xcoords.push_back(1.125);
        xcoords.push_back(1.25);
        xcoords.push_back(1.375);
        xcoords.push_back(1.5);
        xcoords.push_back(1.625);
        xcoords.push_back(1.75);
        xcoords.push_back(1.875);
        xcoords.push_back(2.0);
    }
    std::vector<double> ycoords;
    double yval = 0.0;
    for (int i = 0; i < 9; ++i)
    {
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        ycoords.push_back(yval);
        yval += 0.125;
    }

    Node& coords = domain["coordsets/coords"];
    coords["type"] = "explicit";
    coords["values/x"].set(xcoords);
    coords["values/y"].set(ycoords);

    Node& topo = domain["topologies/topo"];
    topo["coordset"] = "coords";
    topo["type"] = "structured";

    topo["elements/origin/i0"] = 8;
    topo["elements/origin/j0"] = 0;
    topo["elements/dims/i"] = 8;
    topo["elements/dims/j"] = 8;

    //Set up an element-centered field
    Node& elt_field = domain["fields/elt_field"];
    elt_field["association"] = "element";
    elt_field["topology"] = "topo";

    std::vector<double> vals(64, 1.5);
    elt_field["values"].set(vals);

    // Set up vertex fields xpos and ypos which will hold the x and y
    // coordinate positions.  These are redundant to the coordinate positions
    // held in the coordset, and will be used to test that the transformation
    // of vertex fields matches the transformation of coordsets.
    Node& xpos = domain["fields/xpos"];
    xpos["association"] = "vertex";
    xpos["topology"] = "topo";
    xpos["values"].set(xcoords);

    Node& ypos = domain["fields/ypos"];
    ypos["association"] = "vertex";
    ypos["topology"] = "topo";
    ypos["values"].set(ycoords);

    Node& adjset = domain["adjsets/adjset"];
    adjset["association"] =  "vertex";
    adjset["topology"] =  "topo";

    Node& group = adjset["groups/group_000000"];
    std::vector<int> nbrs(2);
    nbrs[0] = 1;
    nbrs[1] = 0;
    group["neighbors"].set(nbrs);
    group["rank"] = 0;

    group["windows/window_000001/level_id"] = 1;
    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/dims/i"] = 1;
    group["windows/window_000001/dims/j"] = 9;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
    group["windows/window_000000/level_id"] = 0;
    group["windows/window_000000/origin/i"] = 4;
    group["windows/window_000000/origin/j"] = 0;
    group["windows/window_000000/dims/i"] = 1;
    group["windows/window_000000/dims/j"] = 5;
    group["windows/window_000000/ratio/i"] = 2;
    group["windows/window_000000/ratio/j"] = 2;
}

void test_polytopal_create_fine_domain_2d_rotated(Node& domain)
{
    domain["state/domain_id"] = 1;
    domain["state/level_id"] = 1;

    std::vector<double> xcoords;
    std::vector<double> ycoords;
    // Domain 1 is rotated so +j moves in +x and +i moves in -y.
    for (int j = 0; j < 9; ++j)
    {
        const double xval = 1.0 + 0.125 * j;
        for (int i = 0; i < 9; ++i)
        {
            xcoords.push_back(xval);
            ycoords.push_back(1.0 - 0.125 * i);
        }
    }

    Node& coords = domain["coordsets/coords"];
    coords["type"] = "explicit";
    coords["values/x"].set(xcoords);
    coords["values/y"].set(ycoords);

    Node& topo = domain["topologies/topo"];
    topo["coordset"] = "coords";
    topo["type"] = "structured";

    topo["elements/origin/i0"] = 8;
    topo["elements/origin/j0"] = 0;
    topo["elements/dims/i"] = 8;
    topo["elements/dims/j"] = 8;

    Node& elt_field = domain["fields/elt_field"];
    elt_field["association"] = "element";
    elt_field["topology"] = "topo";

    std::vector<double> vals(64, 1.5);
    elt_field["values"].set(vals);

    Node& xpos = domain["fields/xpos"];
    xpos["association"] = "vertex";
    xpos["topology"] = "topo";
    xpos["values"].set(xcoords);

    Node& ypos = domain["fields/ypos"];
    ypos["association"] = "vertex";
    ypos["topology"] = "topo";
    ypos["values"].set(ycoords);

    Node& adjset = domain["adjsets/adjset"];
    adjset["association"] =  "vertex";
    adjset["topology"] =  "topo";

    Node& group = adjset["groups/group_000000"];
    std::vector<int> nbrs(2);
    nbrs[0] = 1;
    nbrs[1] = 0;
    group["neighbors"].set(nbrs);
    group["rank"] = 0;

    std::vector<int> orientation(2);
    orientation[0] = 2;
    orientation[1] = -1;
    group["orientation"].set(orientation);

    group["windows/window_000001/level_id"] = 1;
    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/dims/i"] = 9;
    group["windows/window_000001/dims/j"] = 1;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
    group["windows/window_000000/level_id"] = 0;
    group["windows/window_000000/origin/i"] = 4;
    group["windows/window_000000/origin/j"] = 0;
    group["windows/window_000000/dims/i"] = 1;
    group["windows/window_000000/dims/j"] = 5;
    group["windows/window_000000/ratio/i"] = 2;
    group["windows/window_000000/ratio/j"] = 2;
}

void test_polytopal_rotate_domain_1_orientation_2d(Node& domain)
{
    Node& group = domain["adjsets/adjset/groups/group_000001"];

    std::vector<int> orientation(2);
    orientation[0] = -2;
    orientation[1] = 1;
    group["orientation"].set(orientation);

    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/dims/i"] = 9;
    group["windows/window_000001/dims/j"] = 1;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
}

void test_polytopal_create_fine_domain_3d(Node& domain)
{
    domain["state/domain_id"] = 1;
    domain["state/level_id"] = 1;

    std::vector<double> xcoords;
    for (int k = 0; k < 9; ++k)
    {
        for (int j = 0; j < 9; ++j)
        {
            xcoords.push_back(1.0);
            xcoords.push_back(1.125);
            xcoords.push_back(1.25);
            xcoords.push_back(1.375);
            xcoords.push_back(1.5);
            xcoords.push_back(1.625);
            xcoords.push_back(1.75);
            xcoords.push_back(1.875);
            xcoords.push_back(2.0);
        }
    }

    std::vector<double> ycoords;
    double yval = 0.0;
    for (int k = 0; k < 9; ++k)
    {
        for (int j = 0; j < 9; ++j)
        {
            for (int i = 0; i < 9; ++i)
            {   
                ycoords.push_back(yval);
            }
            yval += 0.125;
        }
    }

    std::vector<double> zcoords;
    double zval = 0.0;
    for (int k = 0; k < 9; ++k)
    {
        for (int j = 0; j < 9; ++j)
        {
            for (int i = 0; i < 9; ++i)
            {
                zcoords.push_back(zval);
            }
        }
        zval += 0.125;
    }

    Node& coords = domain["coordsets/coords"];
    coords["type"] = "explicit";
    coords["values/x"].set(xcoords);
    coords["values/y"].set(ycoords);
    coords["values/z"].set(zcoords);

    Node& topo = domain["topologies/topo"];
    topo["coordset"] = "coords";
    topo["type"] = "structured";

    topo["elements/origin/i0"] = 8;
    topo["elements/origin/j0"] = 0;
    topo["elements/origin/k0"] = 0;
    topo["elements/dims/i"] = 8;
    topo["elements/dims/j"] = 8;
    topo["elements/dims/k"] = 8;

    //Set up an element-centered field
    Node& elt_field = domain["fields/elt_field"];
    elt_field["association"] = "element";
    elt_field["topology"] = "topo";

    std::vector<double> vals(512, 1.5);
    elt_field["values"].set(vals);

    Node& adjset = domain["adjsets/adjset"];
    adjset["association"] =  "vertex";
    adjset["topology"] =  "topo";

    Node& group = adjset["groups/group_000000"];
    std::vector<int> nbrs(2);
    nbrs[0] = 1;
    nbrs[1] = 0;
    group["neighbors"].set(nbrs);
    group["rank"] = 0;

    group["windows/window_000001/level_id"] = 1;
    group["windows/window_000001/origin/i"] = 8;
    group["windows/window_000001/origin/j"] = 0;
    group["windows/window_000001/origin/k"] = 0;
    group["windows/window_000001/dims/i"] = 1;
    group["windows/window_000001/dims/j"] = 9;
    group["windows/window_000001/dims/k"] = 9;
    group["windows/window_000001/ratio/i"] = 2;
    group["windows/window_000001/ratio/j"] = 2;
    group["windows/window_000001/ratio/k"] = 2;
    group["windows/window_000000/level_id"] = 0;
    group["windows/window_000000/origin/i"] = 4;
    group["windows/window_000000/origin/j"] = 0;
    group["windows/window_000000/origin/k"] = 0;
    group["windows/window_000000/dims/i"] = 1;
    group["windows/window_000000/dims/j"] = 5;
    group["windows/window_000000/dims/k"] = 5;
    group["windows/window_000000/ratio/i"] = 2;
    group["windows/window_000000/ratio/j"] = 2;
    group["windows/window_000000/ratio/k"] = 2;
}

//-----------------------------------------------------------------------------
bool
check_if_hdf5_enabled()
{
    Node io_protos;
    conduit::relay::io::about(io_protos["io"]);
    return io_protos["io/protocols/hdf5"].as_string() == "enabled";
}


void test_verify_topologies_2d(Node& mesh, Node& poly)
{
    Node& poly_topo = poly["topologies/topo"];

    Node info;
    EXPECT_TRUE(conduit::blueprint::mesh::topology::unstructured::verify(
        poly_topo,info));
    EXPECT_EQ(poly_topo["elements/shape"].as_string(), "polygonal");

    index_t num_elems_structured = 0;
    std::vector<Node *> domains = conduit::blueprint::mesh::domains(mesh);
    for(Node *domain : domains)
    {
        Node& struct_topo = (*domain)["topologies/topo"];
        num_elems_structured +=
            struct_topo["elements/dims/i"].as_int() *
            struct_topo["elements/dims/j"].as_int();
    }

    index_t num_sizes = poly_topo["elements/sizes"].dtype().number_of_elements();
    index_t num_offsets = poly_topo["elements/offsets"].dtype().number_of_elements();
    EXPECT_EQ(num_elems_structured, num_sizes);
    EXPECT_EQ(num_elems_structured, num_offsets);
}

void test_verify_topologies_3d(Node& mesh, Node& poly)
{
    Node& poly_topo = poly["topologies/topo"];

    Node info;
    EXPECT_TRUE(conduit::blueprint::mesh::topology::unstructured::verify(
        poly_topo,info));
    EXPECT_EQ(poly_topo["elements/shape"].as_string(), "polyhedral");

    index_t num_elems_structured = 0;
    std::vector<Node *> domains = conduit::blueprint::mesh::domains(mesh);
    for(Node *domain : domains)
    {
        Node& struct_topo = (*domain)["topologies/topo"];
        num_elems_structured +=
            struct_topo["elements/dims/i"].as_int() *
            struct_topo["elements/dims/j"].as_int() *
            struct_topo["elements/dims/k"].as_int();
    }

    index_t num_sizes = poly_topo["elements/sizes"].dtype().number_of_elements();
    index_t num_offsets = poly_topo["elements/offsets"].dtype().number_of_elements();
    EXPECT_EQ(num_elems_structured, num_sizes);
    EXPECT_EQ(num_elems_structured, num_offsets);
}

void test_verify_fields_2d(Node& poly_topo)
{
    Node info;
    EXPECT_TRUE(conduit::blueprint::mesh::field::verify(
       poly_topo["fields/elt_field"],info));
    EXPECT_TRUE(conduit::blueprint::mesh::field::verify(
       poly_topo["fields/xpos"],info));
    EXPECT_TRUE(conduit::blueprint::mesh::field::verify(
       poly_topo["fields/ypos"],info));
}

void test_verify_original_id_field(const Node& field,
                                   const std::string& topo_name,
                                   const std::string& association,
                                   const index_t expected_count,
                                   const index_t expected_domain)
{
    Node info;
    EXPECT_TRUE(conduit::blueprint::mesh::field::verify(field, info));
    EXPECT_EQ(field["topology"].as_string(), topo_name);
    EXPECT_EQ(field["association"].as_string(), association);
    ASSERT_TRUE(field.has_path("values/domains"));
    ASSERT_TRUE(field.has_path("values/ids"));

    const auto domains = field["values/domains"].as_index_t_accessor();
    const auto ids = field["values/ids"].as_index_t_accessor();
    ASSERT_EQ(domains.number_of_elements(), expected_count);
    ASSERT_EQ(ids.number_of_elements(), expected_count);
    for(index_t i = 0; i < expected_count; ++i)
    {
        EXPECT_EQ(domains[i], expected_domain);
        EXPECT_EQ(ids[i], i);
    }
}


//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, amr_2d_transform_serial)
{
    int par_rank;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    Node mesh, info;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_coarse_domain_2d(domain_0);
        test_polytopal_create_fine_domain_2d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_to_polytopal_amr_2d_transform_serial_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);


    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_2d(mesh, poly);
        test_verify_fields_2d(poly);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, to_polytopal_single_domain_original_ids)
{
    int par_rank,par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);
    if (par_size > 1) return;

    Node mesh, info;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_2d(domain_0);
        // The helper adds an adjset referencing a fine neighbor domain
        // (domain 1 on rank 1) that does not exist in this single-domain test.
        domain_0.remove("adjsets");
        EXPECT_FALSE(domain_0.has_path("fields/original_element_ids"));
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    if (par_rank == 0)
    {
        ASSERT_TRUE(poly.has_path("fields/original_vertex_ids"));
        ASSERT_TRUE(poly.has_path("fields/original_element_ids"));

        const index_t num_vertices =
            conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);
        const index_t num_elements =
            conduit::blueprint::mesh::topology::length(poly["topologies/topo"]);

        test_verify_original_id_field(poly["fields/original_vertex_ids"],
                                      "topo",
                                      "vertex",
                                      num_vertices,
                                      0);
        test_verify_original_id_field(poly["fields/original_element_ids"],
                                      "topo",
                                      "element",
                                      num_elements,
                                      0);
    }
}

//-----------------------------------------------------------------------------
// This test rotates the axes of Domain 1 by 90 degrees to test
// multi-block axis rotation
//
TEST(conduit_blueprint_mesh_polytopal, amr_2d_transform_serial_rotated_domain_1)
{
    int par_rank;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);

    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    Node mesh, info;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_coarse_domain_2d(domain_0);
        test_polytopal_rotate_domain_1_orientation_2d(domain_0);
        test_polytopal_create_fine_domain_2d_rotated(domain_1);
    }

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base =
        "tout_to_to_polytopal_amr_2d_transform_serial_rotated_domain_1_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_2d(mesh, poly);
        test_verify_fields_2d(poly);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, amr_3d_transform_serial)
{
    int par_rank;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    Node mesh, info;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_coarse_domain_3d(domain_0);
        test_polytopal_create_fine_domain_3d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_to_polytopal_amr_3d_transform_serial_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);


    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_3d(mesh, poly);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, amr_2d_transform_parallel)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }


    if (par_size == 1) return;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_2d(domain_0);
    }
    else if (par_rank == 1)
    {
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_fine_domain_2d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_to_polytopal_amr_2d_transform_parallel_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;

    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_2d(mesh, poly);

        test_verify_fields_2d(poly);
    }
    else if (par_rank == 1)
    {
        test_verify_topologies_2d(mesh, poly);

        test_verify_fields_2d(poly);
    }
}

//-----------------------------------------------------------------------------
// This test rotates the axes of Domain 1 by 90 degrees to test
// multi-block axis rotation
//
TEST(conduit_blueprint_mesh_polytopal, amr_2d_transform_parallel_rotated_domain_1)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    if (par_size == 1) return;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_2d(domain_0);
        test_polytopal_rotate_domain_1_orientation_2d(domain_0);
    }
    else if (par_rank == 1)
    {
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_fine_domain_2d_rotated(domain_1);
    }

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base =
        "tout_to_to_polytopal_amr_2d_transform_parallel_rotated_domain_1_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;

    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_2d(mesh, poly);
        test_verify_fields_2d(poly);
    }
    else if (par_rank == 1)
    {
        test_verify_topologies_2d(mesh, poly);
        test_verify_fields_2d(poly);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, amr_3d_transform_parallel)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }


    if (par_size == 1) return;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_3d(domain_0);
    }
    else if (par_rank == 1)
    {
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_fine_domain_3d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_to_polytopal_amr_3d_transform_parallel_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;

    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    if (par_rank == 0)
    {
        test_verify_topologies_3d(mesh, poly);
    }
    else if (par_rank == 1)
    {
        test_verify_topologies_3d(mesh, poly);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, to_polytopal_amr_2d_transform_parallel)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    if (par_size == 1) return;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_2d(domain_0);
    }
    else if (par_rank == 1)
    {
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_fine_domain_2d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_polytopal_amr_2d_transform_parallel_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);
    if (par_rank == 0)
    {
        test_verify_topologies_2d(mesh, poly);
    }
    else if (par_rank == 1)
    {
        test_verify_topologies_2d(mesh, poly);
    }
}


//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, to_polytopal_source_vertex_ids_2d)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    // With one rank both domains are on rank 0, otherwise domain d is
    // on rank d.
    if (par_rank == 0)
    {
        test_polytopal_create_coarse_domain_2d(mesh["domain_000000"]);
        if (par_size == 1)
        {
            test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
        }
    }
    else if (par_rank == 1)
    {
        test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
    }

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    if (par_rank > 1)
    {
        return;
    }

    // The original domains, regenerated, to look up the source values.
    Node orig[2];
    test_polytopal_create_coarse_domain_2d(orig[0]);
    test_polytopal_create_fine_domain_2d(orig[1]);

    ASSERT_TRUE(poly.has_path("fields/polytopal_source_vertex_ids"));
    const Node &field = poly["fields/polytopal_source_vertex_ids"];
    EXPECT_EQ(field["association"].as_string(), "vertex");
    EXPECT_EQ(field["topology"].as_string(), "topo");
    ASSERT_TRUE(field.has_path("values/domains"));
    ASSERT_TRUE(field.has_path("values/ids"));
    ASSERT_TRUE(field.has_path("values/ranks"));

    const index_t num_vertices =
        conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);
    const auto domains = field["values/domains"].as_index_t_accessor();
    const auto ids = field["values/ids"].as_index_t_accessor();
    const auto ranks = field["values/ranks"].as_index_t_accessor();
    ASSERT_EQ(domains.number_of_elements(), num_vertices);
    ASSERT_EQ(ids.number_of_elements(), num_vertices);
    ASSERT_EQ(ranks.number_of_elements(), num_vertices);

    const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
    const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();

    // Every polytopal vertex must name an existing original vertex whose
    // value is the polytopal vertex's value.
    index_t from_other_domain = 0;
    for(index_t v = 0; v < num_vertices; ++v)
    {
        ASSERT_TRUE(domains[v] == 0 || domains[v] == 1);
        const Node &src = orig[domains[v]];
        const auto xpos = src["fields/xpos/values"].as_float64_accessor();
        const auto ypos = src["fields/ypos/values"].as_float64_accessor();
        ASSERT_GE(ids[v], 0);
        ASSERT_LT(ids[v], xpos.number_of_elements());

        EXPECT_EQ(ranks[v], (par_size == 1) ? 0 : domains[v]);
        EXPECT_EQ(x[v], xpos[ids[v]]);
        EXPECT_EQ(y[v], ypos[ids[v]]);

        // With two ranks, the coarse rank's vertices from domain 1 are
        // the added coarse-fine boundary vertices.
        if (par_size > 1 && par_rank == 0 && domains[v] == 1)
        {
            ++from_other_domain;
        }
    }

    if (par_size > 1 && par_rank == 0)
    {
        EXPECT_GT(from_other_domain, 0);
    }
}

//-----------------------------------------------------------------------------
// Checks that the polytopal vertex field called name equals scale times the
// polytopal x coordinate (xpos), y coordinate (ypos) or x + y (sum).
static void
test_verify_transferred_fields_2d(const Node &poly,
                                  const std::string &name,
                                  const double scale)
{
    const index_t num_vertices =
        conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);
    const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
    const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();

    ASSERT_TRUE(poly.has_path("fields/" + name));
    const Node &field = poly["fields/" + name];
    EXPECT_EQ(field["association"].as_string(), "vertex");
    EXPECT_EQ(field["topology"].as_string(), "topo");
    const auto vals = field["values"].as_float64_accessor();
    ASSERT_EQ(vals.number_of_elements(), num_vertices);
    for(index_t v = 0; v < num_vertices; ++v)
    {
        const double expected = (name == "xpos") ? x[v] :
                                (name == "ypos") ? y[v] : x[v] + y[v];
        EXPECT_EQ(vals[v], scale * expected);
    }
}

//-----------------------------------------------------------------------------
// Same layout as to_polytopal_source_vertex_ids_2d: with one rank both domains
// are on rank 0, otherwise domain d is on rank d and the other ranks have no
// domains.
TEST(conduit_blueprint_mesh_polytopal, polytopal_vertex_transfer_2d)
{
    Node mesh;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    if (par_rank == 0)
    {
        test_polytopal_create_coarse_domain_2d(mesh["domain_000000"]);
        if (par_size == 1)
        {
            test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
        }
    }
    else if (par_rank == 1)
    {
        test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
    }

    // sum exists on the original mesh only, so execute has to create it
    for(Node *dom : conduit::blueprint::mesh::domains(mesh))
    {
        const auto xpos = (*dom)["fields/xpos/values"].as_float64_accessor();
        const auto ypos = (*dom)["fields/ypos/values"].as_float64_accessor();
        std::vector<double> sum;
        for(index_t i = 0; i < xpos.number_of_elements(); ++i)
        {
            sum.push_back(xpos[i] + ypos[i]);
        }
        (*dom)["fields/sum/association"] = "vertex";
        (*dom)["fields/sum/topology"] = "topo";
        (*dom)["fields/sum/values"].set(sum);
    }

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    const bool has_poly = !poly.dtype().is_empty();

    // Start from zeros on the polytopal mesh so only the transfer can
    // produce the right values.
    if (has_poly)
    {
        const index_t num_vertices =
            conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);
        const std::vector<double> zeros(num_vertices, 0.0);
        poly["fields/xpos/values"].set(zeros);
        poly["fields/ypos/values"].set(zeros);

        // to_polytopal carries every input field over, so remove sum to
        // make execute create it.
        poly["fields"].remove_child("sum");
    }

    conduit::blueprint::mpi::mesh::PolytopalVertexTransfer
        transfer(mesh, poly, MPI_COMM_WORLD);

    // First call: two existing fields and one that is created
    Node exec_options;
    exec_options["fields"].append().set("xpos");
    exec_options["fields"].append().set("ypos");
    exec_options["fields"].append().set("sum");
    transfer.execute(mesh, exec_options, poly);

    if (has_poly)
    {
        test_verify_transferred_fields_2d(poly, "xpos", 1.0);
        test_verify_transferred_fields_2d(poly, "ypos", 1.0);
        test_verify_transferred_fields_2d(poly, "sum", 1.0);
    }

    // Change the original data, then reuse the same plan for one field
    for(Node *dom : conduit::blueprint::mesh::domains(mesh))
    {
        float64_array xpos = (*dom)["fields/xpos/values"].value();
        for(index_t i = 0; i < xpos.number_of_elements(); ++i)
        {
            xpos[i] *= 2.0;
        }
    }

    Node exec_options2;
    exec_options2["fields"].append().set("xpos");
    transfer.execute(mesh, exec_options2, poly);

    if (has_poly)
    {
        // xpos was refreshed, the fields not requested were left alone
        test_verify_transferred_fields_2d(poly, "xpos", 2.0);
        test_verify_transferred_fields_2d(poly, "ypos", 1.0);
        test_verify_transferred_fields_2d(poly, "sum", 1.0);
    }

    // A field that is not on the original mesh is an error on every rank
    Node bad_options;
    bad_options["fields"].append().set("not_a_field");
    EXPECT_THROW(transfer.execute(mesh, bad_options, poly), conduit::Error);
}

//-----------------------------------------------------------------------------
// Same layout as polytopal_vertex_transfer_2d. Checks the coordinates option,
// which copies the explicit x and y arrays of the original coordsets into the
// coordset of the polytopal mesh.
TEST(conduit_blueprint_mesh_polytopal, polytopal_vertex_transfer_coordinates_2d)
{
    Node mesh;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    if (par_rank == 0)
    {
        test_polytopal_create_coarse_domain_2d(mesh["domain_000000"]);
        if (par_size == 1)
        {
            test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
        }
    }
    else if (par_rank == 1)
    {
        test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
    }

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    const bool has_poly = !poly.dtype().is_empty();

    // The polytopal coordinates before the transfer
    std::vector<double> old_x, old_y;
    if (has_poly)
    {
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        for(index_t v = 0; v < x.number_of_elements(); ++v)
        {
            old_x.push_back(x[v]);
            old_y.push_back(y[v]);
        }

        // Zero a field so the later call that only has fields is meaningful
        const std::vector<double> zeros(old_x.size(), 0.0);
        poly["fields/xpos/values"].set(zeros);
    }

    conduit::blueprint::mpi::mesh::PolytopalVertexTransfer
        transfer(mesh, poly, MPI_COMM_WORLD);

    // Double x on the original mesh, leave y alone
    for(Node *dom : conduit::blueprint::mesh::domains(mesh))
    {
        float64_array x = (*dom)["coordsets/coords/values/x"].value();
        for(index_t i = 0; i < x.number_of_elements(); ++i)
        {
            x[i] *= 2.0;
        }
    }

    // coordinates without any fields
    Node coord_options;
    coord_options["coordinates"] = "true";
    transfer.execute(mesh, coord_options, poly);

    if (has_poly)
    {
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        ASSERT_EQ(x.number_of_elements(), (index_t)old_x.size());
        ASSERT_EQ(y.number_of_elements(), (index_t)old_y.size());
        for(index_t v = 0; v < x.number_of_elements(); ++v)
        {
            EXPECT_EQ(x[v], 2.0 * old_x[v]);
            EXPECT_EQ(y[v], old_y[v]);
        }
    }

    // A call with fields and no coordinates leaves the coordinates alone
    Node field_options;
    field_options["fields"].append().set("xpos");
    transfer.execute(mesh, field_options, poly);

    if (has_poly)
    {
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto xpos = poly["fields/xpos/values"].as_float64_accessor();
        ASSERT_EQ(xpos.number_of_elements(), (index_t)old_x.size());
        for(index_t v = 0; v < x.number_of_elements(); ++v)
        {
            // xpos on the original mesh was not doubled
            EXPECT_EQ(x[v], 2.0 * old_x[v]);
            EXPECT_EQ(xpos[v], old_x[v]);
        }
    }

    // Coordinates together with fields in one call
    Node both_options;
    both_options["coordinates"] = "true";
    both_options["fields"].append().set("ypos");
    transfer.execute(mesh, both_options, poly);

    if (has_poly)
    {
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        const auto ypos = poly["fields/ypos/values"].as_float64_accessor();
        for(index_t v = 0; v < y.number_of_elements(); ++v)
        {
            EXPECT_EQ(y[v], old_y[v]);
            EXPECT_EQ(ypos[v], old_y[v]);
        }
    }

    // Neither fields nor coordinates is an error on every rank
    Node empty_options;
    EXPECT_THROW(transfer.execute(mesh, empty_options, poly), conduit::Error);

    // The coordinates option needs explicit original coordsets. A uniform
    // coordset has the same vertex count, so the plan is not stale and the
    // coordinates check is the one that fails, on every rank.
    for(Node *dom : conduit::blueprint::mesh::domains(mesh))
    {
        const index_t ni = (*dom)["topologies/topo/elements/dims/i"].to_index_t() + 1;
        const index_t nj = (*dom)["topologies/topo/elements/dims/j"].to_index_t() + 1;
        Node &cset = (*dom)["coordsets/coords"];
        cset.reset();
        cset["type"] = "uniform";
        cset["dims/i"] = ni;
        cset["dims/j"] = nj;
    }
    EXPECT_THROW(transfer.execute(mesh, coord_options, poly), conduit::Error);
}

//-----------------------------------------------------------------------------
// Both domains are on rank 0, as in amr_2d_transform_serial, so the combine
// in to_polytopal merges the vertices they share at x = 1. The field val is
// 1000 * domain id + vertex id, so the two copies of a shared vertex differ
// and the polytopal value shows which copy to_polytopal kept. The transfer
// has to give back exactly what to_polytopal produced.
TEST(conduit_blueprint_mesh_polytopal, polytopal_vertex_transfer_merged_domains_2d)
{
    Node mesh;

    int par_rank;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);

    if (par_rank == 0)
    {
        test_polytopal_create_coarse_domain_2d(mesh["domain_000000"]);
        test_polytopal_create_fine_domain_2d(mesh["domain_000001"]);
    }

    for(Node *dom : conduit::blueprint::mesh::domains(mesh))
    {
        const index_t id = (*dom)["state/domain_id"].to_index_t();
        const index_t nverts =
            conduit::blueprint::mesh::coordset::length((*dom)["coordsets/coords"]);
        std::vector<double> val;
        for(index_t i = 0; i < nverts; ++i)
        {
            val.push_back(1000.0 * id + i);
        }
        (*dom)["fields/val/association"] = "vertex";
        (*dom)["fields/val/topology"] = "topo";
        (*dom)["fields/val/values"].set(val);
    }

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    const bool has_poly = !poly.dtype().is_empty();

    std::vector<double> expected_val, expected_x, expected_y;
    if (has_poly)
    {
        const index_t num_vertices =
            conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);

        // 25 coarse vertices and 4 added ones, plus 81 fine vertices, minus
        // the 9 on x = 1 that exist in both domains.
        EXPECT_EQ(num_vertices, 101);

        const Node &src = poly["fields/polytopal_source_vertex_ids/values"];
        const auto domains = src["domains"].as_index_t_accessor();
        const auto ids = src["ids"].as_index_t_accessor();
        const auto val = poly["fields/val/values"].as_float64_accessor();
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        ASSERT_EQ(val.number_of_elements(), num_vertices);

        // The source map names the vertex whose value was kept at each
        // merged vertex.
        index_t from_fine = 0;
        for(index_t v = 0; v < num_vertices; ++v)
        {
            EXPECT_EQ(val[v], 1000.0 * domains[v] + ids[v]);
            expected_val.push_back(val[v]);
            expected_x.push_back(x[v]);
            expected_y.push_back(y[v]);
            if (domains[v] == 1)
            {
                ++from_fine;
            }
        }
        EXPECT_GT(from_fine, 0);

        // Zero the values and the coordinates, so only the transfer can
        // restore them. The merged coordinates are strided arrays.
        float64_array xarr = poly["coordsets/coords/values/x"].value();
        float64_array yarr = poly["coordsets/coords/values/y"].value();
        for(index_t v = 0; v < num_vertices; ++v)
        {
            xarr[v] = 0.0;
            yarr[v] = 0.0;
        }
        poly["fields/val/values"].set(std::vector<double>(num_vertices, 0.0));
    }

    conduit::blueprint::mpi::mesh::PolytopalVertexTransfer
        transfer(mesh, poly, MPI_COMM_WORLD);

    Node exec_options;
    exec_options["coordinates"] = "true";
    exec_options["fields"].append().set("val");
    transfer.execute(mesh, exec_options, poly);

    if (has_poly)
    {
        const auto val = poly["fields/val/values"].as_float64_accessor();
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        ASSERT_EQ(val.number_of_elements(), (index_t)expected_val.size());
        for(index_t v = 0; v < val.number_of_elements(); ++v)
        {
            EXPECT_EQ(val[v], expected_val[v]);
            EXPECT_EQ(x[v], expected_x[v]);
            EXPECT_EQ(y[v], expected_y[v]);
        }
    }
}

//-----------------------------------------------------------------------------
// Domain 1 is rotated, so the coarse-fine boundary is traversed in opposite
// directions by the two domains and to_polygonal takes its flip path. Same
// placement as polytopal_vertex_transfer_2d: one rank has both domains,
// otherwise domain d is on rank d. Checks that every polytopal vertex,
// including the vertices added to the coarse domain, names a source vertex
// with the same coordinates and values, and that the transfer restores them.
TEST(conduit_blueprint_mesh_polytopal, polytopal_vertex_transfer_rotated_2d)
{
    Node mesh;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    if (par_rank == 0)
    {
        test_polytopal_create_coarse_domain_2d(mesh["domain_000000"]);
        test_polytopal_rotate_domain_1_orientation_2d(mesh["domain_000000"]);
        if (par_size == 1)
        {
            test_polytopal_create_fine_domain_2d_rotated(mesh["domain_000001"]);
        }
    }
    else if (par_rank == 1)
    {
        test_polytopal_create_fine_domain_2d_rotated(mesh["domain_000001"]);
    }

    // The original domains, regenerated, to look up the source values.
    Node orig[2];
    test_polytopal_create_coarse_domain_2d(orig[0]);
    test_polytopal_create_fine_domain_2d_rotated(orig[1]);

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    const bool has_poly = !poly.dtype().is_empty();

    std::vector<double> expected_x, expected_y;
    if (has_poly)
    {
        const index_t num_vertices =
            conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);
        const Node &src = poly["fields/polytopal_source_vertex_ids/values"];
        const auto domains = src["domains"].as_index_t_accessor();
        const auto ids = src["ids"].as_index_t_accessor();
        const auto ranks = src["ranks"].as_index_t_accessor();
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        const auto xpos = poly["fields/xpos/values"].as_float64_accessor();
        const auto ypos = poly["fields/ypos/values"].as_float64_accessor();

        index_t added = 0;
        for(index_t v = 0; v < num_vertices; ++v)
        {
            ASSERT_TRUE(domains[v] == 0 || domains[v] == 1);
            const Node &odom = orig[domains[v]];
            const auto oxpos = odom["fields/xpos/values"].as_float64_accessor();
            const auto oypos = odom["fields/ypos/values"].as_float64_accessor();
            ASSERT_GE(ids[v], 0);
            ASSERT_LT(ids[v], oxpos.number_of_elements());

            EXPECT_EQ(ranks[v], (par_size == 1) ? 0 : domains[v]);
            EXPECT_EQ(x[v], oxpos[ids[v]]);
            EXPECT_EQ(y[v], oypos[ids[v]]);
            EXPECT_EQ(xpos[v], oxpos[ids[v]]);
            EXPECT_EQ(ypos[v], oypos[ids[v]]);

            expected_x.push_back(x[v]);
            expected_y.push_back(y[v]);

            // The coarse rank has vertices from domain 1 only when they
            // were added at the coarse-fine boundary.
            if (par_size > 1 && par_rank == 0 && domains[v] == 1)
            {
                ++added;
            }
        }
        if (par_size > 1 && par_rank == 0)
        {
            // The window has 5 coarse vertices and 9 fine ones, so 4 are
            // added.
            EXPECT_EQ(added, 4);
        }

        // Zero what the transfer has to restore
        const std::vector<double> zeros(num_vertices, 0.0);
        poly["fields/xpos/values"].set(zeros);
        poly["fields/ypos/values"].set(zeros);
        float64_array xarr = poly["coordsets/coords/values/x"].value();
        float64_array yarr = poly["coordsets/coords/values/y"].value();
        for(index_t v = 0; v < num_vertices; ++v)
        {
            xarr[v] = 0.0;
            yarr[v] = 0.0;
        }
    }

    conduit::blueprint::mpi::mesh::PolytopalVertexTransfer
        transfer(mesh, poly, MPI_COMM_WORLD);

    Node exec_options;
    exec_options["coordinates"] = "true";
    exec_options["fields"].append().set("xpos");
    exec_options["fields"].append().set("ypos");
    transfer.execute(mesh, exec_options, poly);

    if (has_poly)
    {
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        const auto xpos = poly["fields/xpos/values"].as_float64_accessor();
        const auto ypos = poly["fields/ypos/values"].as_float64_accessor();
        ASSERT_EQ(x.number_of_elements(), (index_t)expected_x.size());
        for(index_t v = 0; v < x.number_of_elements(); ++v)
        {
            EXPECT_EQ(x[v], expected_x[v]);
            EXPECT_EQ(y[v], expected_y[v]);
            EXPECT_EQ(xpos[v], expected_x[v]);
            EXPECT_EQ(ypos[v], expected_y[v]);
        }
    }
}

//-----------------------------------------------------------------------------
// A mesh whose coarse-fine windows have partial corners (ratio 2, no rotation).
// Domain 0 is the coarse domain used above. Domains 1 and 2 are two fine
// domains stacked along its right edge:
//
//   domain 1 has fine vertex rows j = 1..5, padded to rows 0..6 in its window
//            (partial_lo 1, partial_hi 1), coarse window vertices j = 0..2
//   domain 2 has fine vertex rows j = 5..8, padded to rows 4..8 in its window
//            (partial_lo 1, partial_hi 0), coarse window vertices j = 2..4
//
// The two fine domains share row 5. Domain 0 gets 4 added vertices, rows 1 and
// 3 of domain 1 and rows 5 and 7 of domain 2. Row 5 is also in the window of
// domain 1, and to_polygonal drops it there (the ratio 2 tie-breaker for
// partial_hi == 1) so that only domain 2 contributes it. The fine domains also
// have a same-level group between them.
//
// Placement: one rank has all three domains. With two ranks, domains 0 and 1
// are on rank 0 and domain 2 is on rank 1, so rank 0 merges domains and
// receives vertices from another rank. With three or more ranks domain d is on
// rank d.
static int
test_polytopal_partial_corner_rank_2d(const int domain_id, const int par_size)
{
    if (par_size >= 3)
    {
        return domain_id;
    }
    return (par_size == 2 && domain_id == 2) ? 1 : 0;
}

static std::string
test_polytopal_partial_corner_name_2d(const std::string &prefix, const int id)
{
    return prefix + "_00000" + std::to_string(id);
}

static Node &
test_polytopal_partial_corner_group_2d(Node &domain,
                                       const int id,
                                       const int nbr_id,
                                       const int par_size)
{
    Node &group = domain["adjsets/adjset/groups/" +
        test_polytopal_partial_corner_name_2d("group", nbr_id)];
    std::vector<int> nbrs(2);
    nbrs[0] = id;
    nbrs[1] = nbr_id;
    group["neighbors"].set(nbrs);
    group["rank"] = test_polytopal_partial_corner_rank_2d(nbr_id, par_size);
    return group;
}

// partial_lo and partial_hi are only given on the fine side of a window pair
static void
test_polytopal_partial_corner_window_2d(Node &group,
                                        const int id,
                                        const int level,
                                        const int origin_i,
                                        const int origin_j,
                                        const int dims_i,
                                        const int dims_j,
                                        const int partial_lo = -1,
                                        const int partial_hi = -1)
{
    Node &win = group["windows/" +
        test_polytopal_partial_corner_name_2d("window", id)];
    win["level_id"] = level;
    win["origin/i"] = origin_i;
    win["origin/j"] = origin_j;
    win["dims/i"] = dims_i;
    win["dims/j"] = dims_j;
    win["ratio/i"] = 2;
    win["ratio/j"] = 2;
    if (partial_lo >= 0)
    {
        win["partial_lo/i"] = 0;
        win["partial_lo/j"] = partial_lo;
        win["partial_hi/i"] = 0;
        win["partial_hi/j"] = partial_hi;
    }
}

static void
test_polytopal_create_partial_corner_domain_2d(Node &domain,
                                               const int id,
                                               const int par_size)
{
    index_t nverts = 0;
    if (id == 0)
    {
        test_polytopal_create_coarse_domain_2d(domain);
        domain["adjsets/adjset/groups"].reset();
        nverts = 25;

        Node &ga = test_polytopal_partial_corner_group_2d(domain, 0, 1, par_size);
        test_polytopal_partial_corner_window_2d(ga, 0, 0, 4, 0, 1, 3);
        test_polytopal_partial_corner_window_2d(ga, 1, 1, 8, 0, 1, 7, 1, 1);

        Node &gb = test_polytopal_partial_corner_group_2d(domain, 0, 2, par_size);
        test_polytopal_partial_corner_window_2d(gb, 0, 0, 4, 2, 1, 3);
        test_polytopal_partial_corner_window_2d(gb, 2, 1, 8, 4, 1, 5, 1, 0);
    }
    else
    {
        // First fine vertex row and number of vertex rows
        const int j0 = (id == 1) ? 1 : 5;
        const int nrows = (id == 1) ? 5 : 4;
        nverts = 9 * nrows;

        domain["state/domain_id"] = id;
        domain["state/level_id"] = 1;

        std::vector<double> xcoords;
        std::vector<double> ycoords;
        for (int r = 0; r < nrows; ++r)
        {
            for (int i = 0; i < 9; ++i)
            {
                xcoords.push_back(1.0 + 0.125 * i);
                ycoords.push_back(0.125 * (j0 + r));
            }
        }

        Node &coords = domain["coordsets/coords"];
        coords["type"] = "explicit";
        coords["values/x"].set(xcoords);
        coords["values/y"].set(ycoords);

        Node &topo = domain["topologies/topo"];
        topo["coordset"] = "coords";
        topo["type"] = "structured";
        topo["elements/origin/i0"] = 8;
        topo["elements/origin/j0"] = j0;
        topo["elements/dims/i"] = 8;
        topo["elements/dims/j"] = nrows - 1;

        Node &elt_field = domain["fields/elt_field"];
        elt_field["association"] = "element";
        elt_field["topology"] = "topo";
        elt_field["values"].set(std::vector<double>(8 * (nrows - 1), 1.5));

        Node &xpos = domain["fields/xpos"];
        xpos["association"] = "vertex";
        xpos["topology"] = "topo";
        xpos["values"].set(xcoords);

        Node &ypos = domain["fields/ypos"];
        ypos["association"] = "vertex";
        ypos["topology"] = "topo";
        ypos["values"].set(ycoords);

        domain["adjsets/adjset/association"] = "vertex";
        domain["adjsets/adjset/topology"] = "topo";

        // The group with the coarse domain
        Node &gc = test_polytopal_partial_corner_group_2d(domain, id, 0, par_size);
        if (id == 1)
        {
            test_polytopal_partial_corner_window_2d(gc, 1, 1, 8, 0, 1, 7, 1, 1);
            test_polytopal_partial_corner_window_2d(gc, 0, 0, 4, 0, 1, 3);
        }
        else
        {
            test_polytopal_partial_corner_window_2d(gc, 2, 1, 8, 4, 1, 5, 1, 0);
            test_polytopal_partial_corner_window_2d(gc, 0, 0, 4, 2, 1, 3);
        }

        // The same-level group with the other fine domain, along row 5
        const int other = (id == 1) ? 2 : 1;
        Node &gf = test_polytopal_partial_corner_group_2d(domain, id, other, par_size);
        test_polytopal_partial_corner_window_2d(gf, id, 1, 8, 5, 9, 1);
        test_polytopal_partial_corner_window_2d(gf, other, 1, 8, 5, 9, 1);
    }

    // Different at every vertex of every domain, so the two copies of a
    // shared vertex differ.
    std::vector<double> val;
    for (index_t i = 0; i < nverts; ++i)
    {
        val.push_back(1000.0 * id + i);
    }
    domain["fields/val/association"] = "vertex";
    domain["fields/val/topology"] = "topo";
    domain["fields/val/values"].set(val);
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, polytopal_vertex_transfer_partial_corners_2d)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    for (int d = 0; d < 3; ++d)
    {
        if (test_polytopal_partial_corner_rank_2d(d, par_size) == par_rank)
        {
            test_polytopal_create_partial_corner_domain_2d(
                mesh[test_polytopal_partial_corner_name_2d("domain", d)],
                d,
                par_size);
        }
    }

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh", mesh, info, MPI_COMM_WORLD));

    // The original domains, regenerated, to look up the source values.
    Node orig[3];
    for (int d = 0; d < 3; ++d)
    {
        test_polytopal_create_partial_corner_domain_2d(orig[d], d, par_size);
    }

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE(conduit::blueprint::mpi::verify("mesh", poly, info, MPI_COMM_WORLD));

    const bool has_poly = !poly.dtype().is_empty();

    std::vector<double> expected_x, expected_y, expected_xpos, expected_ypos,
                        expected_val;
    if (has_poly)
    {
        const index_t num_vertices =
            conduit::blueprint::mesh::coordset::length(poly["coordsets/coords"]);

        // The distinct vertices on this rank, counted by hand
        index_t expected_count = 0;
        if (par_size == 1)
        {
            expected_count = 93;
        }
        else if (par_size == 2)
        {
            expected_count = (par_rank == 0) ? 69 : 36;
        }
        else
        {
            expected_count = (par_rank == 0) ? 29 : ((par_rank == 1) ? 45 : 36);
        }
        EXPECT_EQ(num_vertices, expected_count);

        const Node &src = poly["fields/polytopal_source_vertex_ids/values"];
        const auto domains = src["domains"].as_index_t_accessor();
        const auto ids = src["ids"].as_index_t_accessor();
        const auto ranks = src["ranks"].as_index_t_accessor();
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        const auto xpos = poly["fields/xpos/values"].as_float64_accessor();
        const auto ypos = poly["fields/ypos/values"].as_float64_accessor();
        const auto val = poly["fields/val/values"].as_float64_accessor();
        ASSERT_EQ(domains.number_of_elements(), num_vertices);

        std::vector<index_t> from_fine;
        for(index_t v = 0; v < num_vertices; ++v)
        {
            ASSERT_GE(domains[v], 0);
            ASSERT_LT(domains[v], 3);
            const Node &odom = orig[domains[v]];
            const auto oxpos = odom["fields/xpos/values"].as_float64_accessor();
            const auto oypos = odom["fields/ypos/values"].as_float64_accessor();
            ASSERT_GE(ids[v], 0);
            ASSERT_LT(ids[v], oxpos.number_of_elements());

            EXPECT_EQ(ranks[v], test_polytopal_partial_corner_rank_2d(
                                    static_cast<int>(domains[v]), par_size));
            EXPECT_EQ(x[v], oxpos[ids[v]]);
            EXPECT_EQ(y[v], oypos[ids[v]]);
            EXPECT_EQ(xpos[v], oxpos[ids[v]]);
            EXPECT_EQ(ypos[v], oypos[ids[v]]);
            EXPECT_EQ(val[v], 1000.0 * domains[v] + ids[v]);

            expected_x.push_back(x[v]);
            expected_y.push_back(y[v]);
            expected_xpos.push_back(xpos[v]);
            expected_ypos.push_back(ypos[v]);
            expected_val.push_back(val[v]);

            if (domains[v] != 0)
            {
                from_fine.push_back(1000 * domains[v] + ids[v]);
            }
        }

        // With domain 0 alone on rank 0, its vertices from the fine domains
        // are exactly the added ones: rows 1 and 3 of domain 1 (ids 0 and 18)
        // and rows 5 and 7 of domain 2 (ids 0 and 18). Row 5 of domain 1,
        // id 36, must not be there.
        if (par_size >= 3 && par_rank == 0)
        {
            std::sort(from_fine.begin(), from_fine.end());
            const std::vector<index_t> expected_fine =
                {1000, 1018, 2000, 2018};
            EXPECT_EQ(from_fine, expected_fine);
        }

        // Zero what the transfer has to restore
        const std::vector<double> zeros(num_vertices, 0.0);
        poly["fields/xpos/values"].set(zeros);
        poly["fields/ypos/values"].set(zeros);
        poly["fields/val/values"].set(zeros);
        float64_array xarr = poly["coordsets/coords/values/x"].value();
        float64_array yarr = poly["coordsets/coords/values/y"].value();
        for(index_t v = 0; v < num_vertices; ++v)
        {
            xarr[v] = 0.0;
            yarr[v] = 0.0;
        }
    }

    conduit::blueprint::mpi::mesh::PolytopalVertexTransfer
        transfer(mesh, poly, MPI_COMM_WORLD);

    Node exec_options;
    exec_options["coordinates"] = "true";
    exec_options["fields"].append().set("xpos");
    exec_options["fields"].append().set("ypos");
    exec_options["fields"].append().set("val");
    transfer.execute(mesh, exec_options, poly);

    if (has_poly)
    {
        const auto x = poly["coordsets/coords/values/x"].as_float64_accessor();
        const auto y = poly["coordsets/coords/values/y"].as_float64_accessor();
        const auto xpos = poly["fields/xpos/values"].as_float64_accessor();
        const auto ypos = poly["fields/ypos/values"].as_float64_accessor();
        const auto val = poly["fields/val/values"].as_float64_accessor();
        ASSERT_EQ(x.number_of_elements(), (index_t)expected_x.size());
        for(index_t v = 0; v < x.number_of_elements(); ++v)
        {
            EXPECT_EQ(x[v], expected_x[v]);
            EXPECT_EQ(y[v], expected_y[v]);
            EXPECT_EQ(xpos[v], expected_xpos[v]);
            EXPECT_EQ(ypos[v], expected_ypos[v]);
            EXPECT_EQ(val[v], expected_val[v]);
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_blueprint_mesh_polytopal, to_polytopal_amr_3d_transform_parallel)
{
    Node mesh, info;

    int par_rank;
    int par_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &par_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &par_size);

    // for file output prefer hdf5, fall back to yaml
    std::string protocol = "yaml";

    if(check_if_hdf5_enabled())
    {
        protocol = "hdf5";
    }

    if (par_size == 1) return;

    if (par_rank == 0)
    {
        Node& domain_0 = mesh["domain_000000"];
        test_polytopal_create_coarse_domain_3d(domain_0);
    }
    else if (par_rank == 1)
    {
        Node& domain_1 = mesh["domain_000001"];
        test_polytopal_create_fine_domain_3d(domain_1);
    }

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",mesh,info, MPI_COMM_WORLD));

    std::string output_base = "tout_to_polytopal_amr_3d_transform_parallel_";

    conduit::relay::mpi::io::blueprint::save_mesh(mesh,
                                                  output_base + "input",
                                                  protocol,
                                                  MPI_COMM_WORLD);

    Node poly;
    conduit::blueprint::mpi::mesh::to_polytopal(mesh, poly, "topo", MPI_COMM_WORLD);

    EXPECT_TRUE( conduit::blueprint::mpi::verify("mesh",poly,info, MPI_COMM_WORLD));

    conduit::relay::mpi::io::blueprint::save_mesh(poly,
                                                  output_base + "result",
                                                  protocol,
                                                  MPI_COMM_WORLD);
    if (par_rank == 0)
    {
        test_verify_topologies_3d(mesh, poly);
    }
    else if (par_rank == 1)
    {
        test_verify_topologies_3d(mesh, poly);
    }
}


int main(int argc, char* argv[])
{
    int result = 0;

    ::testing::InitGoogleTest(&argc, argv);
    MPI_Init(&argc, &argv);
    result = RUN_ALL_TESTS();
    MPI_Finalize();

    return result;
}
