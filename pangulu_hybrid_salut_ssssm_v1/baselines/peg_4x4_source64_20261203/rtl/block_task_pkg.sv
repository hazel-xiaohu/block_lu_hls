package block_task_pkg;
  typedef enum logic [1:0] {GETRF, GESSM, TSTRF, SSSSM} opcode_t;
  // Matrix handles resolve through the pool descriptor table. The scheduler
  // dispatches after all incoming edges retire and uses gid for completion.
  typedef struct packed {
    opcode_t opcode;
    logic [31:0] gid, a_matrix, l_matrix, u_matrix;
    logic [31:0] tile_row, tile_col, tile_inner;
    logic [6:0] rows, cols, inner_dim; // active extents within a 64x64 tile
  } Block_Task_Descriptor;

  typedef struct packed {
    logic [5:0] src_col, dst_col;
    logic [31:0] scalar;
    logic [6:0] packets; // zero for an empty canonical vector
    logic last_op;
  } Sparse_Update_MicroOp;

  typedef struct packed {
    logic [7:0] mask;
    logic [7:0][31:0] row_id;
    logic [7:0][31:0] value;
  } CSC8_Packet;
endpackage
