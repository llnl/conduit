// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: conduit_serialize.cpp
///
//-----------------------------------------------------------------------------

#include "conduit.hpp"

#include <iostream>
#include "gtest/gtest.h"
using namespace conduit;



//-----------------------------------------------------------------------------
TEST(conduit_serialize, test_1)
{

    uint32   a_val  = 10;
    uint32   b_val  = 20;

    Node n;
    n["a"] = a_val;
    n["b"] = b_val;

    EXPECT_EQ(n["a"].as_uint32(),a_val);
    EXPECT_EQ(n["b"].as_uint32(),b_val);


    n.schema().print();
    std::vector<uint8> bytes;

    Schema s_schema;
    n.serialize(bytes);
    n.schema().compact_to(s_schema);
    
    s_schema.print();

    std::cout << *((uint32*)&bytes[0]) << std::endl;

	Node n2(s_schema,&bytes[0],true);
    EXPECT_EQ(n2["a"].as_uint32(),a_val);
    EXPECT_EQ(n2["b"].as_uint32(),b_val);
}

//-----------------------------------------------------------------------------
TEST(conduit_serialize, test_2)
{

    uint32   a_val  = 10;
    uint32   b_val  = 20;
    float64  c_val  = 30.0;

    Node n;
    n["a"] = a_val;
    n["b"] = b_val;
    n["c"] = c_val;
    n["here"]["there"] = a_val;

    EXPECT_EQ(n["a"].as_uint32(),a_val);
    EXPECT_EQ(n["b"].as_uint32(),b_val);
    EXPECT_EQ(n["c"].as_float64(),c_val);
    EXPECT_EQ(n["here"]["there"].as_uint32(),a_val);

    n.schema().print();
    std::vector<uint8> bytes;
    n.serialize(bytes);

    Schema c_schema;
    n.schema().compact_to(c_schema);
    Node n2(c_schema,&bytes[0],true);
    n2.schema().print();
    EXPECT_EQ(n2["a"].as_uint32(),a_val);
    EXPECT_EQ(n2["b"].as_uint32(),b_val);
    EXPECT_EQ(n2["c"].as_float64(),c_val);
    EXPECT_EQ(n2["here"]["there"].as_uint32(),a_val);
    EXPECT_EQ(1,n2["here"].number_of_children());

}

//-----------------------------------------------------------------------------
TEST(conduit_serialize, compact)
{
    float64 vals[] = { 100.0,
                      -100.0, 
                       200.0,
                      -200.0,
                       300.0,
                      -300.0,
                       400.0,
                      -400.0,
                       500.0,
                      -500.0};

    Generator g("{dtype: float64, length: 5, stride: 16, offset:8}",
                "conduit_json",
                vals);

    Node n(g,true);


    EXPECT_EQ(n.info()["total_strided_bytes"].to_uint64(),72);
    
    std::vector<uint8> nc_bytes;
    Schema nc_s;
    
    n.schema().print();
    n.schema().compact_to(nc_s);
    nc_s.print();

    n.serialize(nc_bytes);
    EXPECT_EQ(nc_bytes.size(),40);
    
    Node nc(nc_s,&nc_bytes[0],true);


    EXPECT_EQ(n.as_float64_array()[1],-200.0);
    EXPECT_EQ(nc.as_float64_ptr()[1],-200.0);

    nc.schema().print();
    nc.print();
    nc.info().print();
    
    EXPECT_EQ(nc.info()["total_strided_bytes"].to_uint64(),40);
    
}


//-----------------------------------------------------------------------------
// Test for https://github.com/LLNL/conduit/issues/226
//
// Adapted from: test from @tomvierjahn's fork (linked above)
//-----------------------------------------------------------------------------

TEST(conduit_serialize, seralize_multiple)
{
    Node node;
    node["a/b/c"].set((uint8)1);
    node["a/b/d"].set((uint8)2);
    node["a/e"].set((uint8)3);
    
    std::string schema;
    std::vector<uint8> bytes;
    
    Schema s_compact;
    // serialize
    node.schema().compact_to(s_compact);
    schema = s_compact.to_json();
    node.serialize(bytes);
    
    const std::vector<uint8> bytes_serialization1(bytes);
    const std::string schema_serialization1(schema);

    
    Node second_node;
    second_node.set_data_using_schema(Schema(schema), bytes.data());
    EXPECT_EQ(node["a/b/c"].as_uint8(), second_node["a/b/c"].as_uint8());
    EXPECT_EQ(node["a/b/d"].as_uint8(), second_node["a/b/d"].as_uint8());
    EXPECT_EQ(node["a/e"].as_uint8(), second_node["a/e"].as_uint8());
    
    // serialize again 
    second_node.schema().compact_to(s_compact);
    schema = s_compact.to_json();
    second_node.serialize(bytes);
    
    const std::vector<uint8> bytes_serialization2(bytes);
    const std::string schema_serialization2(schema);
    
    EXPECT_EQ(bytes_serialization1, bytes_serialization2);
    EXPECT_EQ(schema_serialization1, schema_serialization2);
    
    Node third_node;
    third_node.set_data_using_schema(Schema(schema), bytes.data());
    
    node.schema().print();
    node.print();
    
    second_node.schema().print();
    second_node.print();
    
    
    third_node.schema().print();
    third_node.print();


    EXPECT_EQ(node["a/b/c"].as_uint8(), third_node["a/b/c"].as_uint8());
    EXPECT_EQ(node["a/b/d"].as_uint8(), third_node["a/b/d"].as_uint8());
    EXPECT_EQ(node["a/e"].as_uint8(), third_node["a/e"].as_uint8());
}



//-----------------------------------------------------------------------------
// serialize() into a byte vector must pack the children of an object or list
// compactly, even when a leaf before them is strided (non-compact).
//-----------------------------------------------------------------------------
TEST(conduit_serialize, serialize_strided_children)
{
    // every other value is the one we describe
    float64 f64_vals[] = { 1.0, -1.0, 2.0, -2.0, 3.0, -3.0};
    // three int32 values with a stride of 12 bytes
    int32   i32_vals[] = { 10, -1, -1, 20, -1, -1, 30};

    Node n;
    n["a"].set_external(DataType::float64(3,0,2*sizeof(float64)),f64_vals);
    n["b"].set(DataType::int64(2));
    int64_array b_vals = n["b"].value();
    b_vals[0] = 42;
    b_vals[1] = 43;
    n["c/lst"].append().set_external(DataType::int32(3,0,3*sizeof(int32)),
                                     i32_vals);
    n["c/lst"].append().set((float32)3.5f);
    n["c/str"] = "hello";
    n["d"].set((uint8)7);

    EXPECT_FALSE(n.is_compact());

    Node n_compact;
    n.compact_to(n_compact);

    std::vector<uint8> bytes;
    n.serialize(bytes);
    EXPECT_EQ((index_t)bytes.size(), n.total_bytes_compact());

    // the bytes must match the compact data exactly
    std::vector<uint8> compact_bytes;
    n_compact.serialize(compact_bytes);
    EXPECT_EQ(bytes, compact_bytes);

    Schema s_compact;
    n.schema().compact_to(s_compact);
    Node n_res(s_compact,bytes.data(),true);

    Node info;
    EXPECT_FALSE(n.diff(n_res,info));
    info.print();

    EXPECT_EQ(n_res["b"].as_int64_ptr()[0],42);
    EXPECT_EQ(n_res["b"].as_int64_ptr()[1],43);
    EXPECT_EQ(n_res["c/lst"][0].as_int32_ptr()[2],30);
    EXPECT_EQ(n_res["c/lst"][1].as_float32(),3.5f);
    EXPECT_EQ(n_res["c/str"].as_string(),"hello");
    EXPECT_EQ(n_res["d"].as_uint8(),7);

    // serialize to a file should produce the same bytes
    n.serialize("tout_conduit_serialize_strided_children.bin");
    Node n_load;
    n_load.load("tout_conduit_serialize_strided_children.bin",s_compact);
    EXPECT_FALSE(n.diff(n_load,info));
}
