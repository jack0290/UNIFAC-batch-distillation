#include "list.h"

#ifdef SUPPRESS_WARNINGS
#pragma warning( disable : 4047 )		// 'ULONG_PTR' differs in levels of indirection from 'LPVOID'
#pragma warning( disable : 4022 )		// 'ListStart': pointer mismatch for actual parameter 1
#endif

/*
	List
*/

static ULONG_PTR ListRange( LPVOID buffer, LPVOID memory, UINT type, UINT capacity ) {
	return ( ULONG_PTR ) buffer + capacity*type - ( ULONG_PTR ) memory;
}

static LPVOID ListStart( LPVOID buffer, UINT type, UINT capacity, UINT size, ListOrder order ) {
	switch( order ) {

		// add to front
	case LIST_PRIORITY_FRONT: 
		return ( ULONG_PTR )buffer + ( capacity-size )*type;

		// usually add to back, but atm adding to front.
		// give some space
	case LIST_TMP_FRONT:
		return ( ULONG_PTR )buffer + type;

		// usually add to front, but atm adding to back.
		// give some space
	case LIST_TMP_BACK:
		return ( ULONG_PTR )buffer + ( capacity-size-1 )*type;

	default:
		return buffer;
	};
}

static VOID ListAssert( List* list ) {
#ifdef USE_ASSERT
	Assert( list );

	ULONG_PTR buffer, memory;
	UINT type, size, capacity;

	buffer = list->buffer;
	memory = list->memory;

	type = list->type;
	size = list->size;
	capacity = list->capacity;

	Assert( ( type > 0 ) );
	Assert( ( size <= capacity ) );
	Assert( ( memory >= buffer ) );
	Assert( ( memory == NULL ) == ( buffer == NULL ) );
	Assert( ( memory + size*type <= buffer + capacity*type ) );		
	
	// yes, <= is valid here. memory points to the data start.
	// if we're priority front with only capactity, then reading memory is out of range.
#else
	UNREFERENCED_PARAMETER( list );
#endif
}

// globals.
LPVOID ListPtrAssert( List* list, UINT index, UINT typesize ) {
	ListAssert( list );
	Assert( list->memory );
	Assert( list->type == typesize );
	Assert( index < list->capacity );		// some initialisation code relies on this not being list->size
	AssertOnlyParameter( typesize );

	return ( ULONG_PTR )list->memory + index*list->type;
}

LPVOID ListPtrRaw( List* list, UINT index ) {
	ListAssert( list );
	Assert( list->memory );
	Assert( index < list->capacity );		// some initialisation code relies on this not being list->size

	return ( ULONG_PTR )list->memory + index*list->type;
}

UINT ListSize( List* list ) {
	ListAssert( list );
	return list->size;
}

VOID ListConstruct( List* list, UINT type ) {
	list->buffer = NULL;
	list->memory = NULL;

	list->type	 = type;
	list->size	 = 0;
	list->capacity = 0;

	ListAssert( list );
}

VOID ListReserve( List* list, UINT capacity, ListOrder order, BOOL setabs ) {
	ListAssert( list );

	LPVOID buffer, memory, oldbuffer;
	UINT type, size, oldcapacity;

	oldcapacity = list->capacity;
	size		= list->size;

	if( setabs ) {
		// clip.
		if( capacity < size )
			capacity = size;

		// for realloc, the calculation should be size + memory-buffer,
		// but that would mean shrink to fit wouldn't actually always shrink,
		// so we just do the normal alloc/free case.

		// in abs mode, snap capacity up or down.
		if( oldcapacity == capacity )
			return;

		if( !capacity ) {
			ListDeallocate( list );
			return;
		}
	}

	// done, already exceeded capacity.
	else if( oldcapacity >= capacity )
		return;

	oldbuffer = list->buffer;
	type	  = list->type;

	// if we had some capacity, try to realloc.
	//
	// we can always do this if we're if we're growing,
	// but only when shrinking if we didn't have any data,
	// or if shrinking could never move memory out of range.
	//
	// these three conditions can be removed if capacity < size 
	// is changed to capacity < size + memory-buffer
	if( oldcapacity > 0 && ( capacity >= oldcapacity || !size || oldbuffer == list->memory ) ) {
		buffer = memrealloc( type * capacity, oldbuffer, type * oldcapacity );

		// realloc was successful, write it in.
		if( buffer ) {
			Assert( buffer == oldbuffer );		// can't have moved!!

			// prepare this for next time.
			// this handles the shrinking case with no data - we won't end up out of range.
			if( !size )
				list->memory = ListStart( buffer, type, capacity, size, order );

			// copy this out.
			list->capacity = capacity;
			ListAssert( list );
			return;
		}
	}

	// allocate
	// we can place memory in the middle if we need
	buffer = memalloc( type * capacity );
	memory = ListStart( buffer, type, capacity, size, order );

	if( size > 0 ) {
		ULONG_PTR range = ListRange( buffer, memory, type, capacity );
		Assert( range >= size*type );

		// copy over old data
		memcpy_s( memory, range, list->memory, size*type );
	}

	Assert( oldbuffer != buffer );
	memfree( oldcapacity * type, oldbuffer );

	// copy out
	list->buffer = buffer;
	list->memory = memory;
	list->capacity = capacity;

	ListAssert( list );
}

VOID ListDeallocate( List* list ) {
	ListAssert( list );

	memfree( list->capacity * list->type, list->buffer );

	list->buffer = NULL;
	list->memory = NULL;

	// leave type hanging around
	list->size = 0;
	list->capacity = 0;
	ListAssert( list );
}

VOID ListClearMaintainAlloc( List* list, ListOrder order ) {
	ListAssert( list );

	// reset size and memory ptr
	list->size = 0;
	list->memory = ListStart( list->buffer, list->type, list->capacity, 0, order );

	ListAssert( list );
}

VOID ListPushBack( List* list, UINT add, ListOrder order, LPVOID data ) {
	ListAssert( list );
	Assert( data );

	ULONG_PTR buffer, memory, ptr;
	UINT type, size, capacity;

	// copy out
	buffer = list->buffer;
	memory = list->memory;
	type = list->type;
	size = list->size;
	capacity = list->capacity;

	// can't be inside the list
	Assert( data < buffer || data >= buffer + type*capacity );

	if( order > LIST_TMP_BACK )
		order = LIST_TMP_BACK;

	// we have totally run out of memory.
	// re-allocate
	if( size >= capacity ) {
		ListReserve( list, capacity + add, order, FALSE );

		// copy new values.
		buffer = list->buffer;
		memory = list->memory;
		capacity = list->capacity;
	}

	// we have run out of space,
	// but not memory. shift
	else if( ( memory + ( size+1 )*type ) > ( buffer + capacity*type ) ) {

		// estimate new buffer position
		ptr = ListStart( buffer, type, capacity, size, order );

		ULONG_PTR range = ListRange( buffer, ptr, type, capacity );
		Assert( range >= size*type );

		// now shift everything toward the buffer.
		// store off new memory ptr
		memmove_s( ptr, range, memory, size*type );
		list->memory = memory = ptr;
	}

	// shift
	Assert( memory >= buffer );
	memory += size*type;

	ULONG_PTR range = ListRange( buffer, memory, type, capacity );
	Assert( range >= type );

	// copy to new pos
	memcpy_s( memory, range, data, type );

	// copy out
	++list->size;
	ListAssert( list );
}

VOID ListPushFront( List* list, UINT add, ListOrder order, LPVOID data ) {
	ListAssert( list );
	Assert( data );

	ULONG_PTR buffer, memory, ptr;
	UINT type, size, capacity;

	buffer = list->buffer;
	memory = list->memory;
	type = list->type;
	size = list->size;
	capacity = list->capacity;

	// can't be inside the list
	Assert( data < buffer || data >= buffer + type*capacity );

	if( order < LIST_TMP_FRONT )
		order = LIST_TMP_FRONT;

	// we have totally run out of memory.
	// re-allocate
	if( size >= capacity ) {
		ListReserve( list, capacity + add, order, FALSE );

		// copy new values.
		buffer = list->buffer;
		memory = list->memory;
		capacity = list->capacity;
	}

	// we have run out of space,
	// but not memory. shift
	else if( ( memory - type ) < ( buffer ) ) {

		// estimate new buffer position.
		ptr = ListStart( buffer, type, capacity, size, order );

		ULONG_PTR range = ListRange( buffer, ptr, type, capacity );
		Assert( range >= size*type );

		// now shift everything toward the buffer.
		// store off new memory ptr
		memmove_s( ptr, range, memory, size*type );
		list->memory = memory = ptr;
	}

	// shift
	memory -= type;
	Assert( memory >= buffer );

	ULONG_PTR range = ListRange( buffer, memory, type, capacity );
	Assert( range >= type );

	// copy to new pos
	memcpy_s( memory, range, data, type );

	// copy out
	list->memory = memory;
	++list->size;

	ListAssert( list );
}

VOID ListPopBack( List* list ) {
	ListAssert( list );
	Assert( list->size > 0 );

	if( list->size > 0 ) {
		--list->size;
	}

	ListAssert( list );
}

VOID ListPopFront( List* list ) {
	ListAssert( list );
	Assert( list->size > 0 );

	if( list->size > 0 ) {
		--list->size;
		list->memory = ( ULONG_PTR )list->memory + list->type;
	}

	ListAssert( list );
}

VOID ListPopBackCount( List* list, UINT sub, ListOrder order ) {
	ListAssert( list );
	Assert( list->size >= sub );
	Assert( sub > 0 );

	// we can fixup memory for next time if we would just clear
	if( sub >= list->size ) {
		ListClearMaintainAlloc( list, order );
	}
	else {
		list->size -= sub;
	}

	ListAssert( list );
}

VOID ListPopFrontCount( List* list, UINT sub, ListOrder order ) {
	ListAssert( list );
	Assert( list->size >= sub );
	Assert( sub > 0 );

	// we can fixup memory for next time if we would just clear
	if( sub >= list->size ) {
		ListClearMaintainAlloc( list, order );
	}
	else {
		list->size -= sub;
		list->memory = ( ULONG_PTR )list->memory + list->type * sub;
	}

	ListAssert( list );
}

#define FILTER_HASH( HashToFilter )			\
	if( HashToFilter == HASH_INVALID )		\
		++HashToFilter

/*
	Hash map
*/
VOID HashMapConstruct( HashMap* map ) {
	map->block = NULL;
	map->numbuckets = 0;
	map->blockOnHeap = FALSE;
}

VOID HashMapReserve( HashMap* map, HashEntry* block, UINT buckets, BOOL blockOnHeap ) {

	Assert( buckets > 0 );

	if( !block ) {
		Assert( blockOnHeap );
		block = memalloc( sizeof( HashEntry ) * buckets );
		blockOnHeap = TRUE;
	}

	map->block = block;
	map->numbuckets = buckets;
	map->blockOnHeap = blockOnHeap;

	// initialise the block
	memset( block, HASH_INVALID, sizeof( HashEntry ) * buckets );
}

VOID HashMapDeallocate( HashMap* map ) {

	HashEntry* block, *tmp, *next;
	UINT i, numbuckets;

	block = map->block;
	numbuckets = map->numbuckets;

	if( !block )
		return;

	for( i=0; i<numbuckets; ++i ) {

		// the first entry (the bucket) is part of one continuous block
		// but later entries are individually allocated on the heap

		tmp = block + i;
		tmp = tmp->next;	// hence, skip one ahead before we start deleting

		while( tmp ) {
			next = tmp->next;
			memfree( sizeof( HashEntry ), tmp );
			tmp = next;
		}
	}

	if( map->blockOnHeap ) {
		memfree( numbuckets * sizeof( HashEntry), map->block );
		map->block = NULL;
	}
}

BOOL HashMapAdd( HashMap* map, UINT hash, INT_PTR value, BOOL collisionOkay ) {
	FILTER_HASH( hash );

	UINT slot;
	HashEntry* entry, *next;

	slot = hash % map->numbuckets;
	entry = map->block + slot;
	
	while( TRUE ) {
		// block is free, use it
		if( entry->hash == HASH_INVALID ) {
			entry->hash = hash;
			entry->value = value;
			return TRUE;
		}
		if( entry->hash == hash ) {
			if( collisionOkay ) {
				entry->value = value;
				return TRUE;
			}

			return FALSE;
		}

		next = entry->next;
		if( !next )
			break;
		entry = next;
	}

	// could not find a free block, have to allocate a new one
	next = memalloc( sizeof( HashEntry ) );
	next->hash	= hash;
	next->value = value;
	next->next  = NULL;		// link into list
	next->prev  = entry;
	entry->next = next;
	return TRUE;
}

BOOL HashMapRemove( HashMap* map, UINT hash ) {
	FILTER_HASH( hash );

	UINT slot;
	HashEntry* entry, *next, *prev;

	slot	= hash % map->numbuckets;
	entry	= map->block + slot;
	prev	= NULL;

	while( TRUE ) {
		next = entry->next;

		if( entry->hash == hash ) {
			// if we have a prev, it means the current block is not part of the initial continuous block
			// i.e. we are on the heap
			if( prev ) {
				prev->next = next;
				memfree( sizeof( HashEntry ), entry );
			}
			else {
				// part of initial block, do not deallocate
				entry->hash = HASH_INVALID;
			}

			if( next )
				next->prev = prev;

			return TRUE;
		}

		prev = entry;
		if( !next )
			break;
		entry = next;
	}

	return FALSE;
}

HashEntry* HashMapFind( HashMap* map, UINT hash ) {
	FILTER_HASH( hash );

	UINT slot;
	HashEntry* entry;

	slot = hash % map->numbuckets;
	entry = map->block + slot;

	while( TRUE ) {
		if( entry->hash == hash )
			return entry;

		entry = entry->next;
		if( !entry )
			break;
	}

	return NULL;
}

UINT GetHash( LPCSTR key ) {
	UINT hash;
	INT c;

	Assert( key );
	hash = 5381;

	// stolen from stack overflow.
	while( ( c = *key++ ) != '\0' ) 
		hash = ( ( hash << 5 ) + hash ) + c;

	return hash;
}

FLOAT FClamp( FLOAT val, FLOAT min, FLOAT max ) {
	if( val<=min )
		return min;
	if( val>=max )
		return max;
	return val;
}

FLOAT FLerpClamped( FLOAT frac, FLOAT min, FLOAT max ) {
	frac = FClamp( frac, 0.f, 1.f );
	return min + (max-min)*frac;
}

FLOAT FLerpExtrapolate( FLOAT frac, FLOAT min, FLOAT max ){
	return min + (max-min)*frac;
}

FLOAT FRemapClamped( FLOAT input, FLOAT a, FLOAT b, FLOAT c, FLOAT d ) {
	FLOAT frac = ( input-a ) / (b-a);
	frac = FClamp( frac, 0.f, 1.f );

	return c + (d-c)*frac;
}

FLOAT FRemapExtrapolate( FLOAT input, FLOAT a, FLOAT b, FLOAT c, FLOAT d ) {
	FLOAT frac = ( input-a ) / (b-a);
	return c + (d-c)*frac;
}