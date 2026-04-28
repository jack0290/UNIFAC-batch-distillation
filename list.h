#ifndef LIST_H
#define LIST_H
#include "main.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
	Declarations.
*/
typedef enum {
	LIST_PRIORITY_BACK,		// this list will be using PushBack/PopBack mostly
	LIST_TMP_BACK,			// don't change the order of these, they need to be like this

	LIST_TMP_FRONT,
	LIST_PRIORITY_FRONT		// this list will be using PushFront/PopFront mostly
} ListOrder;

typedef struct {
	LPVOID buffer;	// internal, do not use.
	LPVOID memory;	// read from here

	UINT type;	// type byte size
	UINT size, capacity;	//
} List;

#define ListPtr( TypeToCast, ListVal, IndexVal )	( ( TypeToCast* ) ( ListPtrAssert( ListVal, IndexVal, sizeof( TypeToCast ) ) ) )

// access
extern LPVOID ListPtrAssert( List* list, UINT index, UINT typesize );
extern LPVOID ListPtrRaw( List* list, UINT index );
extern UINT   ListSize( List* list );

// memory
extern VOID ListConstruct( List* list, UINT type );
extern VOID ListReserve( List* list, UINT capacity, ListOrder order, BOOL setabs );
extern VOID ListDeallocate( List* list );
extern VOID ListClearMaintainAlloc( List* list, ListOrder order );

#define ShrinkToFit( ListVal, PriorityOrder ) 		ListReserve( ListVal, 0, PriorityOrder, TRUE );

extern VOID ListPushBack( List* list, UINT add, ListOrder order, LPVOID data );
extern VOID ListPushFront( List* list, UINT add, ListOrder order, LPVOID data );

extern VOID ListPopBack( List* list );
extern VOID ListPopFront( List* list );

extern VOID ListPopBackCount( List* list, UINT sub, ListOrder order );
extern VOID ListPopFrontCount( List* list, UINT sub, ListOrder order );

#define HASH_INVALID	( 0 )

typedef struct HashEntry {
	UINT hash;		// unsalted
	INT_PTR value;
	struct HashEntry* next, *prev;
} HashEntry;

typedef struct {
	HashEntry* block;
	UINT numbuckets;
	BOOL blockOnHeap;
} HashMap;

#define HashMap_BlockOnHeap		TRUE
#define HashMap_BlockInData		FALSE
extern VOID HashMapConstruct( HashMap* map );
extern VOID HashMapReserve( HashMap* map, HashEntry* block, UINT buckets, BOOL blockOnHeap );
extern VOID HashMapDeallocate( HashMap* map );

#define HashMap_CollisionUpdateValue	TRUE
#define HashMap_CollisionIsFail			FALSE
extern BOOL HashMapAdd( HashMap* map, UINT hash, INT_PTR value, BOOL collisionOkay );	
extern BOOL HashMapRemove( HashMap* map, UINT hash );

extern HashEntry* HashMapFind( HashMap* map, UINT hash );
extern UINT GetHash( LPCSTR key );			// NOTE: internal values used by HashEntry->hash may not match GetHash!!

extern FLOAT FClamp( FLOAT val, FLOAT min, FLOAT max );
extern FLOAT FLerpClamped( FLOAT frac, FLOAT min, FLOAT max );
extern FLOAT FLerpExtrapolate( FLOAT frac, FLOAT min, FLOAT max );
extern FLOAT FRemapClamped( FLOAT input, FLOAT a, FLOAT b, FLOAT c, FLOAT d );
extern FLOAT FRemapExtrapolate( FLOAT input, FLOAT a, FLOAT b, FLOAT c, FLOAT d );

#ifdef __cplusplus
}
#endif

#endif