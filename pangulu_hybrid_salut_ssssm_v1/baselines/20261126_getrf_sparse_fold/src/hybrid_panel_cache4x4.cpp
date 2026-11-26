#include "hybrid_panel_cache4x4.h"

static bool pb_p4x4_read_request(
    pb_hls_u32 client,
    hls::stream<pb_p4x4_panel_request> &r0,
    hls::stream<pb_p4x4_panel_request> &r1,
    hls::stream<pb_p4x4_panel_request> &r2,
    hls::stream<pb_p4x4_panel_request> &r3,
    hls::stream<pb_p4x4_panel_request> &r4,
    hls::stream<pb_p4x4_panel_request> &r5,
    hls::stream<pb_p4x4_panel_request> &r6,
    hls::stream<pb_p4x4_panel_request> &r7,
    pb_p4x4_panel_request &request)
{
#pragma HLS INLINE
    switch (client) {
    case 0U: return r0.read_nb(request);
    case 1U: return r1.read_nb(request);
    case 2U: return r2.read_nb(request);
    case 3U: return r3.read_nb(request);
    case 4U: return r4.read_nb(request);
    case 5U: return r5.read_nb(request);
    case 6U: return r6.read_nb(request);
    default: return r7.read_nb(request);
    }
}

static void pb_p4x4_write_response(
    pb_hls_u32 client,
    const pb_p4x4_panel_word &word,
    hls::stream<pb_p4x4_panel_word> &o0,
    hls::stream<pb_p4x4_panel_word> &o1,
    hls::stream<pb_p4x4_panel_word> &o2,
    hls::stream<pb_p4x4_panel_word> &o3,
    hls::stream<pb_p4x4_panel_word> &o4,
    hls::stream<pb_p4x4_panel_word> &o5,
    hls::stream<pb_p4x4_panel_word> &o6,
    hls::stream<pb_p4x4_panel_word> &o7)
{
#pragma HLS INLINE
    switch (client) {
    case 0U: o0.write(word); break;
    case 1U: o1.write(word); break;
    case 2U: o2.write(word); break;
    case 3U: o3.write(word); break;
    case 4U: o4.write(word); break;
    case 5U: o5.write(word); break;
    case 6U: o6.write(word); break;
    default: o7.write(word); break;
    }
}

struct pb_p4x4_bank_summary {
    pb_hls_u32 requests;
    pb_hls_u32 hits;
    pb_hls_u32 misses;
    pb_hls_u32 errors;
};

struct pb_p4x4_refill_request {
    pb_hls_u32 bank;
    pb_hls_u32 absolute;
    pb_hls_u32 count;
    bool stop;
};

struct pb_p4x4_refill_word {
    pb_hls_u32 index;
    pb_hls_lword lane0;
    pb_hls_lword lane1;
    pb_hls_lword lane2;
    pb_hls_lword lane3;
};

static void pb_p4x4_write_bank_request(
    pb_hls_u32 bank,const pb_p4x4_panel_request &request,
    hls::stream<pb_p4x4_panel_request> &b0,
    hls::stream<pb_p4x4_panel_request> &b1,
    hls::stream<pb_p4x4_panel_request> &b2,
    hls::stream<pb_p4x4_panel_request> &b3)
{
#pragma HLS INLINE
    if (bank==0U) b0.write(request);
    else if (bank==1U) b1.write(request);
    else if (bank==2U) b2.write(request);
    else b3.write(request);
}

static bool pb_p4x4_read_bank_response(
    pb_hls_u32 bank,pb_p4x4_panel_word &word,
    hls::stream<pb_p4x4_panel_word> &b0,
    hls::stream<pb_p4x4_panel_word> &b1,
    hls::stream<pb_p4x4_panel_word> &b2,
    hls::stream<pb_p4x4_panel_word> &b3)
{
#pragma HLS INLINE
    if (bank==0U) return b0.read_nb(word);
    if (bank==1U) return b1.read_nb(word);
    if (bank==2U) return b2.read_nb(word);
    return b3.read_nb(word);
}

/* The front router is intentionally independent of all cache banks.  It can
 * continue accepting requests for bank 1 while bank 0 is returning a long
 * panel, eliminating the single-service head-of-line bottleneck. */
static void pb_p4x4_panel_request_router(
    hls::stream<pb_p4x4_panel_request> &r0,
    hls::stream<pb_p4x4_panel_request> &r1,
    hls::stream<pb_p4x4_panel_request> &r2,
    hls::stream<pb_p4x4_panel_request> &r3,
    hls::stream<pb_p4x4_panel_request> &r4,
    hls::stream<pb_p4x4_panel_request> &r5,
    hls::stream<pb_p4x4_panel_request> &r6,
    hls::stream<pb_p4x4_panel_request> &r7,
    hls::stream<pb_p4x4_panel_request> &b0,
    hls::stream<pb_p4x4_panel_request> &b1,
    hls::stream<pb_p4x4_panel_request> &b2,
    hls::stream<pb_p4x4_panel_request> &b3)
{
#pragma HLS INLINE off
    pb_hls_u32 stopped=0U,stopped_mask=0U,rr=0U;
    while (stopped<PB_P4X4_CLIENTS) {
#pragma HLS PIPELINE II=1
        pb_p4x4_panel_request request={};
        bool got=false;pb_hls_u32 client=PB_P4X4_NO_CLIENT;
#define PB_P4X4_TRY_REQ(ID,STREAM) do { \
            if (!got && ((stopped_mask>>(ID))&1U)==0U) { \
                pb_p4x4_panel_request candidate={}; \
                if (STREAM.read_nb(candidate)) { request=candidate;got=true;client=(ID); } \
            } \
        } while (0)
        /* Every FIFO is probed at most once in one loop iteration.  A
         * runtime-selected stream helper caused HLS 2022.2 to materialize
         * eight possible reads per port and forced II=8. */
        if (rr==0U) {PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);}
        else if (rr==1U) {PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);}
        else if (rr==2U) {PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);}
        else if (rr==3U) {PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);}
        else if (rr==4U) {PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);}
        else if (rr==5U) {PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);}
        else if (rr==6U) {PB_P4X4_TRY_REQ(6U,r6);PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);}
        else {PB_P4X4_TRY_REQ(7U,r7);PB_P4X4_TRY_REQ(0U,r0);PB_P4X4_TRY_REQ(1U,r1);PB_P4X4_TRY_REQ(2U,r2);PB_P4X4_TRY_REQ(3U,r3);PB_P4X4_TRY_REQ(4U,r4);PB_P4X4_TRY_REQ(5U,r5);PB_P4X4_TRY_REQ(6U,r6);}
#undef PB_P4X4_TRY_REQ
        if (!got) continue;
        rr=(client+1U)&7U;
        if (request.stop!=0U) {
            stopped_mask|=1U<<client;++stopped;continue;
        }
        request.client=client;
        const pb_hls_u32 bank=pb_p4x4_panel_bank(request.matrix_id,request.column);
        pb_p4x4_write_bank_request(bank,request,b0,b1,b2,b3);
    }
    /* Per-bank stop tokens are ordered after every request routed to that
     * bank, so no response can be lost during shutdown. */
    pb_p4x4_panel_request stop={};stop.stop=1U;stop.client=PB_P4X4_NO_CLIENT;
    b0.write(stop);b1.write(stop);b2.write(stop);b3.write(stop);
}

template<int BANK>
static void pb_p4x4_panel_bank_service(
    hls::stream<pb_p4x4_panel_request> &in,
    hls::stream<pb_p4x4_panel_word> &out,
    hls::stream<pb_p4x4_panel_invalidate> &invalidate_in,
    hls::stream<pb_p4x4_panel_invalidate_ack> &invalidate_out,
    pb_hls_u32 lane_capacity,
    hls::stream<pb_p4x4_refill_request> &refill_request,
    hls::stream<pb_p4x4_refill_word> &refill_response,
    hls::stream<pb_p4x4_bank_summary> &summary_out)
{
#pragma HLS INLINE off
    pb_hls_lword cache0[PB_P4X4_CACHE_SLOTS_PER_BANK][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache1[PB_P4X4_CACHE_SLOTS_PER_BANK][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache2[PB_P4X4_CACHE_SLOTS_PER_BANK][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache3[PB_P4X4_CACHE_SLOTS_PER_BANK][PB_P4X4_TILE_WORDS];
    pb_hls_u32 tag_matrix[PB_P4X4_CACHE_SLOTS_PER_BANK];
    pb_hls_u32 tag_column[PB_P4X4_CACHE_SLOTS_PER_BANK];
    pb_hls_u32 tag_base[PB_P4X4_CACHE_SLOTS_PER_BANK];
    pb_hls_u32 tag_count[PB_P4X4_CACHE_SLOTS_PER_BANK];
    bool tag_valid[PB_P4X4_CACHE_SLOTS_PER_BANK];
#pragma HLS ARRAY_PARTITION variable=cache0 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache1 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache2 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache3 complete dim=1
#pragma HLS BIND_STORAGE variable=cache0 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache1 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache2 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache3 type=RAM_2P impl=URAM latency=2
#pragma HLS ARRAY_PARTITION variable=tag_matrix complete
#pragma HLS ARRAY_PARTITION variable=tag_column complete
#pragma HLS ARRAY_PARTITION variable=tag_base complete
#pragma HLS ARRAY_PARTITION variable=tag_count complete
#pragma HLS ARRAY_PARTITION variable=tag_valid complete
    for (pb_hls_u32 s=0U;s<PB_P4X4_CACHE_SLOTS_PER_BANK;++s) {
#pragma HLS UNROLL
        tag_valid[s]=false;tag_matrix[s]=tag_column[s]=tag_base[s]=tag_count[s]=0U;
    }
    pb_p4x4_bank_summary stats={};pb_hls_u32 replace=0U;
    bool read_stopped=false,invalidate_stopped=false;
    while (!read_stopped || !invalidate_stopped) {
        pb_p4x4_panel_invalidate invalidation={};
        if (!invalidate_stopped && invalidate_in.read_nb(invalidation)) {
            if (invalidation.stop!=0U) { invalidate_stopped=true;continue; }
            pb_p4x4_panel_invalidate_ack ack={};ack.client=invalidation.client;
            const pb_hls_u32 expected_bank=pb_p4x4_panel_bank(
                invalidation.matrix_id,invalidation.column);
            if (expected_bank!=(pb_hls_u32)BANK ||
                invalidation.client>=PB_P4X4_CLIENTS) {
                ack.status=PB_P4X4_CACHE_BAD_REQUEST;++stats.errors;
            } else {
                const pb_hls_u32 invalid_begin=invalidation.word_base;
                const pb_hls_u32 invalid_end=invalid_begin+invalidation.word_count;
                for (pb_hls_u32 s=0U;s<PB_P4X4_CACHE_SLOTS_PER_BANK;++s) {
#pragma HLS UNROLL
                    const pb_hls_u32 cached_end=tag_base[s]+tag_count[s];
                    if (tag_valid[s] && tag_matrix[s]==invalidation.matrix_id &&
                        tag_column[s]==invalidation.column &&
                        invalid_begin<cached_end && tag_base[s]<invalid_end)
                        tag_valid[s]=false;
                }
                ack.status=PB_P4X4_CACHE_OK;
            }
            invalidate_out.write(ack);continue;
        }
        if (read_stopped) continue;
        pb_p4x4_panel_request request={};
        if (!in.read_nb(request)) continue;
        if (request.stop!=0U) { read_stopped=true;continue; }
        ++stats.requests;
        pb_p4x4_panel_word response={};
        response.client=request.client;response.matrix_id=request.matrix_id;
        response.column=request.column;response.count=request.word_count;
        response.entry_count=request.entry_count;
        const pb_hls_u32 expected_bank=pb_p4x4_panel_bank(
            request.matrix_id,request.column);
        if (expected_bank!=(pb_hls_u32)BANK || request.client>=PB_P4X4_CLIENTS ||
            request.word_count==0U || request.entry_count==0U ||
            request.entry_count>request.word_count*4U ||
            request.entry_count+3U<request.word_count*4U ||
            request.word_base>lane_capacity ||
            request.lane_offset>lane_capacity-request.word_base ||
            request.word_count>lane_capacity-request.lane_offset-request.word_base ||
            request.word_count>PB_P4X4_TILE_WORDS) {
            response.status=request.word_count>PB_P4X4_TILE_WORDS?
                PB_P4X4_CACHE_OVERSIZE:PB_P4X4_CACHE_BAD_REQUEST;
            response.last=1U;++stats.errors;out.write(response);continue;
        }
        pb_hls_u32 slot=PB_P4X4_CACHE_SLOTS_PER_BANK;
        for (pb_hls_u32 s=0U;s<PB_P4X4_CACHE_SLOTS_PER_BANK;++s) {
#pragma HLS UNROLL
            if (tag_valid[s] && tag_matrix[s]==request.matrix_id &&
                tag_column[s]==request.column && tag_base[s]==request.word_base &&
                tag_count[s]==request.word_count) slot=s;
        }
        if (slot<PB_P4X4_CACHE_SLOTS_PER_BANK) ++stats.hits;
        else {
            ++stats.misses;slot=replace;
            replace=(replace+1U)%PB_P4X4_CACHE_SLOTS_PER_BANK;
            tag_valid[slot]=false;
            const pb_hls_u32 absolute=request.lane_offset+request.word_base;
            pb_p4x4_refill_request refill={};
            refill.bank=BANK;refill.absolute=absolute;refill.count=request.word_count;
            refill_request.write(refill);
            for (pb_hls_u32 w=0U;w<request.word_count;++w) {
#pragma HLS PIPELINE II=1
                const pb_p4x4_refill_word item=refill_response.read();
                if (item.index!=w) ++stats.errors;
                cache0[slot][w]=item.lane0;cache1[slot][w]=item.lane1;
                cache2[slot][w]=item.lane2;cache3[slot][w]=item.lane3;
            }
            tag_matrix[slot]=request.matrix_id;tag_column[slot]=request.column;
            tag_base[slot]=request.word_base;tag_count[slot]=request.word_count;
            tag_valid[slot]=true;
        }
        for (pb_hls_u32 w=0U;w<request.word_count;++w) {
#pragma HLS PIPELINE II=1
            response.index=w;response.status=PB_P4X4_CACHE_OK;
            response.last=(w+1U==request.word_count)?1U:0U;
            response.lane0=cache0[slot][w];response.lane1=cache1[slot][w];
            response.lane2=cache2[slot][w];response.lane3=cache3[slot][w];
            out.write(response);
        }
    }
    pb_p4x4_refill_request stop={};stop.bank=BANK;stop.stop=true;
    refill_request.write(stop);
    summary_out.write(stats);
}

static bool pb_p4x4_read_refill_request(
    pb_hls_u32 bank,pb_p4x4_refill_request &request,
    hls::stream<pb_p4x4_refill_request> &r0,
    hls::stream<pb_p4x4_refill_request> &r1,
    hls::stream<pb_p4x4_refill_request> &r2,
    hls::stream<pb_p4x4_refill_request> &r3)
{
#pragma HLS INLINE
    if (bank==0U) return r0.read_nb(request);
    if (bank==1U) return r1.read_nb(request);
    if (bank==2U) return r2.read_nb(request);
    return r3.read_nb(request);
}

static void pb_p4x4_write_refill_word(
    pb_hls_u32 bank,const pb_p4x4_refill_word &word,
    hls::stream<pb_p4x4_refill_word> &o0,
    hls::stream<pb_p4x4_refill_word> &o1,
    hls::stream<pb_p4x4_refill_word> &o2,
    hls::stream<pb_p4x4_refill_word> &o3)
{
#pragma HLS INLINE
    if (bank==0U) o0.write(word);
    else if (bank==1U) o1.write(word);
    else if (bank==2U) o2.write(word);
    else o3.write(word);
}

/* Sole owner of the canonical panel AXI bundles.  Four cache banks continue
 * serving hits independently; only compulsory/capacity misses pass through
 * this refill point.  This satisfies HLS's single-process-per-m_axi rule and
 * provides a clean replacement boundary for a future four-master backend. */
static void pb_p4x4_panel_refill_service(
    hls::stream<pb_p4x4_refill_request> &r0,
    hls::stream<pb_p4x4_refill_request> &r1,
    hls::stream<pb_p4x4_refill_request> &r2,
    hls::stream<pb_p4x4_refill_request> &r3,
    hls::stream<pb_p4x4_refill_word> &o0,
    hls::stream<pb_p4x4_refill_word> &o1,
    hls::stream<pb_p4x4_refill_word> &o2,
    hls::stream<pb_p4x4_refill_word> &o3,
    const pb_hls_lword *lane0_pool,
    const pb_hls_lword *lane1_pool,
    const pb_hls_lword *lane2_pool,
    const pb_hls_lword *lane3_pool,
    pb_hls_u32 lane_capacity)
{
#pragma HLS INLINE off
    pb_hls_u32 stopped=0U,stopped_mask=0U,rr=0U;
    while (stopped<PB_P4X4_CACHE_BANKS) {
        pb_p4x4_refill_request request={};bool got=false;pb_hls_u32 bank=0U;
#define PB_P4X4_TRY_REFILL(ID,STREAM) do { \
            if (!got && ((stopped_mask>>(ID))&1U)==0U) { \
                pb_p4x4_refill_request candidate={}; \
                if (STREAM.read_nb(candidate)) { request=candidate;got=true;bank=(ID); } } \
        } while (0)
        if (rr==0U) {PB_P4X4_TRY_REFILL(0U,r0);PB_P4X4_TRY_REFILL(1U,r1);PB_P4X4_TRY_REFILL(2U,r2);PB_P4X4_TRY_REFILL(3U,r3);}
        else if (rr==1U) {PB_P4X4_TRY_REFILL(1U,r1);PB_P4X4_TRY_REFILL(2U,r2);PB_P4X4_TRY_REFILL(3U,r3);PB_P4X4_TRY_REFILL(0U,r0);}
        else if (rr==2U) {PB_P4X4_TRY_REFILL(2U,r2);PB_P4X4_TRY_REFILL(3U,r3);PB_P4X4_TRY_REFILL(0U,r0);PB_P4X4_TRY_REFILL(1U,r1);}
        else {PB_P4X4_TRY_REFILL(3U,r3);PB_P4X4_TRY_REFILL(0U,r0);PB_P4X4_TRY_REFILL(1U,r1);PB_P4X4_TRY_REFILL(2U,r2);}
#undef PB_P4X4_TRY_REFILL
        if (!got) continue;
        rr=(bank+1U)&3U;
        if (request.stop) {stopped_mask|=1U<<bank;++stopped;continue;}
        const bool valid=request.bank==bank && request.absolute<=lane_capacity &&
            request.count<=lane_capacity-request.absolute;
        /* Invalid ranges are converted into zero data; the bank already
         * counted the originating request as an error during validation, so
         * this path exists only as a bounded protocol fail-safe. */
        for (pb_hls_u32 i=0U;i<request.count;++i) {
#pragma HLS PIPELINE II=1
            pb_p4x4_refill_word word={};word.index=i;
            if (valid) {
                const pb_hls_u32 q=request.absolute+i;
                word.lane0=lane0_pool[q];word.lane1=lane1_pool[q];
                word.lane2=lane2_pool[q];word.lane3=lane3_pool[q];
            }
            pb_p4x4_write_refill_word(bank,word,o0,o1,o2,o3);
        }
    }
}

static void pb_p4x4_panel_response_router(
    hls::stream<pb_p4x4_panel_word> &b0,
    hls::stream<pb_p4x4_panel_word> &b1,
    hls::stream<pb_p4x4_panel_word> &b2,
    hls::stream<pb_p4x4_panel_word> &b3,
    hls::stream<pb_p4x4_panel_word> &o0,
    hls::stream<pb_p4x4_panel_word> &o1,
    hls::stream<pb_p4x4_panel_word> &o2,
    hls::stream<pb_p4x4_panel_word> &o3,
    hls::stream<pb_p4x4_panel_word> &o4,
    hls::stream<pb_p4x4_panel_word> &o5,
    hls::stream<pb_p4x4_panel_word> &o6,
    hls::stream<pb_p4x4_panel_word> &o7,
    hls::stream<pb_p4x4_bank_summary> &s0,
    hls::stream<pb_p4x4_bank_summary> &s1,
    hls::stream<pb_p4x4_bank_summary> &s2,
    hls::stream<pb_p4x4_bank_summary> &s3,
    pb_hls_u32 &requests,pb_hls_u32 &hits,pb_hls_u32 &misses,pb_hls_u32 &errors)
{
#pragma HLS INLINE off
    bool bank_done[PB_P4X4_CACHE_BANKS]={};
#pragma HLS ARRAY_PARTITION variable=bank_done complete
    pb_hls_u32 completed_banks=0U,rr=0U;
    requests=hits=misses=errors=0U;
    while (completed_banks<PB_P4X4_CACHE_BANKS) {
#pragma HLS PIPELINE II=1
        /* Drain payload first; summaries are emitted only after a bank's
         * final payload, so observing one marks that bank complete. */
        pb_p4x4_panel_word word={};bool got=false;pb_hls_u32 selected=0U;
#define PB_P4X4_TRY_RSP(ID,STREAM) do { \
            if (!got) { pb_p4x4_panel_word candidate={}; \
                if (STREAM.read_nb(candidate)) { word=candidate;got=true;selected=(ID); } } \
        } while (0)
        if (rr==0U) {PB_P4X4_TRY_RSP(0U,b0);PB_P4X4_TRY_RSP(1U,b1);PB_P4X4_TRY_RSP(2U,b2);PB_P4X4_TRY_RSP(3U,b3);}
        else if (rr==1U) {PB_P4X4_TRY_RSP(1U,b1);PB_P4X4_TRY_RSP(2U,b2);PB_P4X4_TRY_RSP(3U,b3);PB_P4X4_TRY_RSP(0U,b0);}
        else if (rr==2U) {PB_P4X4_TRY_RSP(2U,b2);PB_P4X4_TRY_RSP(3U,b3);PB_P4X4_TRY_RSP(0U,b0);PB_P4X4_TRY_RSP(1U,b1);}
        else {PB_P4X4_TRY_RSP(3U,b3);PB_P4X4_TRY_RSP(0U,b0);PB_P4X4_TRY_RSP(1U,b1);PB_P4X4_TRY_RSP(2U,b2);}
#undef PB_P4X4_TRY_RSP
        if (got) rr=(selected+1U)&3U;
        if (got) {
            pb_p4x4_write_response(word.client,word,o0,o1,o2,o3,o4,o5,o6,o7);
            continue;
        }
        pb_p4x4_bank_summary summary={};
        if (!bank_done[0]&&s0.read_nb(summary)) bank_done[0]=true;
        else if (!bank_done[1]&&s1.read_nb(summary)) bank_done[1]=true;
        else if (!bank_done[2]&&s2.read_nb(summary)) bank_done[2]=true;
        else if (!bank_done[3]&&s3.read_nb(summary)) bank_done[3]=true;
        else continue;
        ++completed_banks;requests+=summary.requests;hits+=summary.hits;
        misses+=summary.misses;errors+=summary.errors;
    }
}

void pb_p4x4_panel_cache_service(
    hls::stream<pb_p4x4_panel_request> &r0,
    hls::stream<pb_p4x4_panel_request> &r1,
    hls::stream<pb_p4x4_panel_request> &r2,
    hls::stream<pb_p4x4_panel_request> &r3,
    hls::stream<pb_p4x4_panel_request> &r4,
    hls::stream<pb_p4x4_panel_request> &r5,
    hls::stream<pb_p4x4_panel_request> &r6,
    hls::stream<pb_p4x4_panel_request> &r7,
    hls::stream<pb_p4x4_panel_word> &o0,
    hls::stream<pb_p4x4_panel_word> &o1,
    hls::stream<pb_p4x4_panel_word> &o2,
    hls::stream<pb_p4x4_panel_word> &o3,
    hls::stream<pb_p4x4_panel_word> &o4,
    hls::stream<pb_p4x4_panel_word> &o5,
    hls::stream<pb_p4x4_panel_word> &o6,
    hls::stream<pb_p4x4_panel_word> &o7,
    hls::stream<pb_p4x4_panel_invalidate> &i0,
    hls::stream<pb_p4x4_panel_invalidate> &i1,
    hls::stream<pb_p4x4_panel_invalidate> &i2,
    hls::stream<pb_p4x4_panel_invalidate> &i3,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a0,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a1,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a2,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a3,
    const pb_hls_lword *lane0_pool,
    const pb_hls_lword *lane1_pool,
    const pb_hls_lword *lane2_pool,
    const pb_hls_lword *lane3_pool,
    pb_hls_u32 lane_capacity,
    pb_hls_u32 &requests,
    pb_hls_u32 &hits,
    pb_hls_u32 &misses,
    pb_hls_u32 &errors)
{
#pragma HLS INLINE off
#ifndef __SYNTHESIS__
    /* Keep CSim deterministic.  The synthesizable branch below is a nested
     * DATAFLOW network whose four bank processes run concurrently in RTL;
     * Vitis HLS CSim executes those processes sequentially and would block
     * on the first empty routed FIFO. */
    pb_hls_lword cache0[PB_P4X4_CACHE_SLOTS][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache1[PB_P4X4_CACHE_SLOTS][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache2[PB_P4X4_CACHE_SLOTS][PB_P4X4_TILE_WORDS];
    pb_hls_lword cache3[PB_P4X4_CACHE_SLOTS][PB_P4X4_TILE_WORDS];
    pb_hls_u32 tag_matrix[PB_P4X4_CACHE_SLOTS];
    pb_hls_u32 tag_column[PB_P4X4_CACHE_SLOTS];
    pb_hls_u32 tag_base[PB_P4X4_CACHE_SLOTS];
    pb_hls_u32 tag_count[PB_P4X4_CACHE_SLOTS];
    pb_hls_u32 tag_valid[PB_P4X4_CACHE_SLOTS];
#pragma HLS ARRAY_PARTITION variable=cache0 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache1 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache2 complete dim=1
#pragma HLS ARRAY_PARTITION variable=cache3 complete dim=1
#pragma HLS BIND_STORAGE variable=cache0 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache1 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache2 type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=cache3 type=RAM_2P impl=URAM latency=2
#pragma HLS ARRAY_PARTITION variable=tag_matrix complete
#pragma HLS ARRAY_PARTITION variable=tag_column complete
#pragma HLS ARRAY_PARTITION variable=tag_base complete
#pragma HLS ARRAY_PARTITION variable=tag_count complete
#pragma HLS ARRAY_PARTITION variable=tag_valid complete

    requests=hits=misses=errors=0U;
    for (pb_hls_u32 s=0U; s<PB_P4X4_CACHE_SLOTS; ++s) {
#pragma HLS UNROLL
        tag_valid[s]=0U;
        tag_matrix[s]=tag_column[s]=tag_base[s]=tag_count[s]=0U;
    }
    pb_hls_u32 stopped=0U;
    pb_hls_u32 stopped_mask=0U;
    pb_hls_u32 rr=0U;
    pb_hls_u32 replace=0U;
    while (stopped<PB_P4X4_CLIENTS) {
        pb_p4x4_panel_request request={};
        bool got=false;
        pb_hls_u32 client=PB_P4X4_NO_CLIENT;
        for (pb_hls_u32 probe=0U; probe<PB_P4X4_CLIENTS; ++probe) {
#pragma HLS UNROLL factor=1
            const pb_hls_u32 candidate=(rr+probe)&7U;
            if (((stopped_mask>>candidate)&1U)==0U &&
                pb_p4x4_read_request(candidate,r0,r1,r2,r3,r4,r5,r6,r7,request)) {
                client=candidate;
                got=true;
                break;
            }
        }
        if (!got) continue;
        rr=(client+1U)&7U;
        if (request.stop!=0U) {
            stopped_mask|=1U<<client;
            ++stopped;
            continue;
        }
        ++requests;
        pb_p4x4_panel_word response={};
        response.matrix_id=request.matrix_id;
        response.column=request.column;
        response.count=request.word_count;
        response.entry_count=request.entry_count;
        if (request.client!=client || request.word_count==0U ||
            request.entry_count==0U ||
            request.entry_count>request.word_count*4U ||
            request.entry_count+3U<request.word_count*4U ||
            request.word_base>lane_capacity ||
            request.lane_offset>lane_capacity-request.word_base ||
            request.word_count>lane_capacity-request.lane_offset-request.word_base) {
            response.status=PB_P4X4_CACHE_BAD_REQUEST;
            response.last=1U;
            ++errors;
            pb_p4x4_write_response(client,response,o0,o1,o2,o3,o4,o5,o6,o7);
            continue;
        }
        if (request.word_count>PB_P4X4_TILE_WORDS) {
            response.status=PB_P4X4_CACHE_OVERSIZE;
            response.last=1U;
            ++errors;
            pb_p4x4_write_response(client,response,o0,o1,o2,o3,o4,o5,o6,o7);
            continue;
        }
        pb_hls_u32 slot=PB_P4X4_CACHE_SLOTS;
        for (pb_hls_u32 s=0U; s<PB_P4X4_CACHE_SLOTS; ++s) {
#pragma HLS UNROLL
            if (tag_valid[s] && tag_matrix[s]==request.matrix_id &&
                tag_column[s]==request.column && tag_base[s]==request.word_base &&
                tag_count[s]==request.word_count)
                slot=s;
        }
        const bool hit=slot<PB_P4X4_CACHE_SLOTS;
        if (hit) {
            ++hits;
        } else {
            ++misses;
            slot=replace;
            replace=(replace+1U)%PB_P4X4_CACHE_SLOTS;
            tag_valid[slot]=0U;
            const pb_hls_u32 absolute=request.lane_offset+request.word_base;
            for (pb_hls_u32 w=0U; w<request.word_count; ++w) {
#pragma HLS PIPELINE II=1
                cache0[slot][w]=lane0_pool[absolute+w];
                cache1[slot][w]=lane1_pool[absolute+w];
                cache2[slot][w]=lane2_pool[absolute+w];
                cache3[slot][w]=lane3_pool[absolute+w];
            }
            tag_matrix[slot]=request.matrix_id;
            tag_column[slot]=request.column;
            tag_base[slot]=request.word_base;
            tag_count[slot]=request.word_count;
            tag_valid[slot]=1U;
        }
        for (pb_hls_u32 w=0U; w<request.word_count; ++w) {
#pragma HLS PIPELINE II=1
            response.index=w;
            response.status=PB_P4X4_CACHE_OK;
            response.last=(w+1U==request.word_count)?1U:0U;
            response.lane0=cache0[slot][w];
            response.lane1=cache1[slot][w];
            response.lane2=cache2[slot][w];
            response.lane3=cache3[slot][w];
            pb_p4x4_write_response(client,response,o0,o1,o2,o3,o4,o5,o6,o7);
        }
    }
    /* CSim executes this nested network sequentially.  Drain the tagged
     * invalidation phase after all panel reads, mirroring the test shadow's
     * read-then-commit ordering. */
    bool invalidate_done[PB_P4X4_CACHE_BANKS]={};
    pb_hls_u32 invalidate_completed=0U;
    while (invalidate_completed<PB_P4X4_CACHE_BANKS) {
        pb_p4x4_panel_invalidate inv={};
        pb_hls_u32 bank=0U;bool got=false;
        if (!invalidate_done[0]&&i0.read_nb(inv)) {bank=0U;got=true;}
        else if (!invalidate_done[1]&&i1.read_nb(inv)) {bank=1U;got=true;}
        else if (!invalidate_done[2]&&i2.read_nb(inv)) {bank=2U;got=true;}
        else if (!invalidate_done[3]&&i3.read_nb(inv)) {bank=3U;got=true;}
        if (!got) continue;
        if (inv.stop!=0U) {invalidate_done[bank]=true;++invalidate_completed;continue;}
        pb_p4x4_panel_invalidate_ack ack={};ack.client=inv.client;
        ack.status=PB_P4X4_CACHE_OK;
        const pb_hls_u32 begin=inv.word_base,end=begin+inv.word_count;
        for (pb_hls_u32 s=0U;s<PB_P4X4_CACHE_SLOTS;++s) {
            const pb_hls_u32 cached_end=tag_base[s]+tag_count[s];
            if (tag_valid[s]&&tag_matrix[s]==inv.matrix_id&&
                tag_column[s]==inv.column&&begin<cached_end&&tag_base[s]<end)
                tag_valid[s]=0U;
        }
        if (bank==0U)a0.write(ack);else if(bank==1U)a1.write(ack);
        else if(bank==2U)a2.write(ack);else a3.write(ack);
    }
#else
    hls::stream<pb_p4x4_panel_request> bq0("panel_bank_req0");
    hls::stream<pb_p4x4_panel_request> bq1("panel_bank_req1");
    hls::stream<pb_p4x4_panel_request> bq2("panel_bank_req2");
    hls::stream<pb_p4x4_panel_request> bq3("panel_bank_req3");
    hls::stream<pb_p4x4_panel_word> bo0("panel_bank_rsp0");
    hls::stream<pb_p4x4_panel_word> bo1("panel_bank_rsp1");
    hls::stream<pb_p4x4_panel_word> bo2("panel_bank_rsp2");
    hls::stream<pb_p4x4_panel_word> bo3("panel_bank_rsp3");
    hls::stream<pb_p4x4_bank_summary> bs0("panel_bank_summary0");
    hls::stream<pb_p4x4_bank_summary> bs1("panel_bank_summary1");
    hls::stream<pb_p4x4_bank_summary> bs2("panel_bank_summary2");
    hls::stream<pb_p4x4_bank_summary> bs3("panel_bank_summary3");
    hls::stream<pb_p4x4_refill_request> mr0("panel_miss_req0");
    hls::stream<pb_p4x4_refill_request> mr1("panel_miss_req1");
    hls::stream<pb_p4x4_refill_request> mr2("panel_miss_req2");
    hls::stream<pb_p4x4_refill_request> mr3("panel_miss_req3");
    hls::stream<pb_p4x4_refill_word> mw0("panel_miss_rsp0");
    hls::stream<pb_p4x4_refill_word> mw1("panel_miss_rsp1");
    hls::stream<pb_p4x4_refill_word> mw2("panel_miss_rsp2");
    hls::stream<pb_p4x4_refill_word> mw3("panel_miss_rsp3");
#pragma HLS STREAM variable=bq0 depth=8
#pragma HLS STREAM variable=bq1 depth=8
#pragma HLS STREAM variable=bq2 depth=8
#pragma HLS STREAM variable=bq3 depth=8
#pragma HLS STREAM variable=bo0 depth=8
#pragma HLS STREAM variable=bo1 depth=8
#pragma HLS STREAM variable=bo2 depth=8
#pragma HLS STREAM variable=bo3 depth=8
#pragma HLS STREAM variable=bs0 depth=2
#pragma HLS STREAM variable=bs1 depth=2
#pragma HLS STREAM variable=bs2 depth=2
#pragma HLS STREAM variable=bs3 depth=2
#pragma HLS STREAM variable=mr0 depth=2
#pragma HLS STREAM variable=mr1 depth=2
#pragma HLS STREAM variable=mr2 depth=2
#pragma HLS STREAM variable=mr3 depth=2
#pragma HLS STREAM variable=mw0 depth=8
#pragma HLS STREAM variable=mw1 depth=8
#pragma HLS STREAM variable=mw2 depth=8
#pragma HLS STREAM variable=mw3 depth=8
#pragma HLS BIND_STORAGE variable=bq0 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bq1 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bq2 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bq3 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bo0 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bo1 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bo2 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=bo3 type=FIFO impl=SRL
#pragma HLS DATAFLOW
    pb_p4x4_panel_request_router(r0,r1,r2,r3,r4,r5,r6,r7,bq0,bq1,bq2,bq3);
    pb_p4x4_panel_bank_service<0>(bq0,bo0,i0,a0,lane_capacity,mr0,mw0,bs0);
    pb_p4x4_panel_bank_service<1>(bq1,bo1,i1,a1,lane_capacity,mr1,mw1,bs1);
    pb_p4x4_panel_bank_service<2>(bq2,bo2,i2,a2,lane_capacity,mr2,mw2,bs2);
    pb_p4x4_panel_bank_service<3>(bq3,bo3,i3,a3,lane_capacity,mr3,mw3,bs3);
    pb_p4x4_panel_refill_service(mr0,mr1,mr2,mr3,mw0,mw1,mw2,mw3,
        lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_capacity);
    pb_p4x4_panel_response_router(bo0,bo1,bo2,bo3,o0,o1,o2,o3,o4,o5,o6,o7,
        bs0,bs1,bs2,bs3,requests,hits,misses,errors);
#endif
}
