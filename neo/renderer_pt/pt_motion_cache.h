#ifndef __PT_MOTION_CACHE_H__
#define __PT_MOTION_CACHE_H__

#include <stdint.h>
#include <string.h>
#include "idlib/containers/List.h"
#include "idlib/containers/HashIndex.h"
#include "renderer_pt/pt_types.h"

struct ptMotionKey_t {
	unsigned int entityGeneration;
	const void	*model;
	const void	*geometry;
	const void	*ambientSurface;
	const void	*material;
	const void	*geometryOwner;
	const void	*topologySource;

	bool operator==( const ptMotionKey_t &other ) const {
		return entityGeneration == other.entityGeneration && model == other.model
			&& geometry == other.geometry && ambientSurface == other.ambientSurface
			&& material == other.material && geometryOwner == other.geometryOwner
			&& topologySource == other.topologySource;
	}
};

// Identity pointers are compared only, never dereferenced. Geometry is an owned
// snapshot taken after world transformation and polygon offset.
class idPathTracerMotionCache {
public:
	idPathTracerMotionCache()
		: nextSurfaceId( 1 ) {}

	void Clear() {
		previous.Clear();
		current.Clear();
		previousHash.Free();
		currentHash.Free();
		// IDs must not be reused even across map/backend resets.
	}

	void BeginFrame() {
		previous.Clear();
		previous.Swap( current );
		currentHash.Free();
		previousHash.Free();
		for ( int i = 0; i < previous.Num(); i++ ) {
			previousHash.Add( Hash( previous[i].key ), i );
		}
		// Reserve last view's surface count before any owned geometry can be copied.
		current.Resize( previous.Num() );
	}

	int Num() const { return previous.Num() + current.Num(); }

	bool Exhausted() const { return nextSurfaceId == 0; }

	int NumVertices() const {
		int count = 0;
		for ( int i = 0; i < previous.Num(); i++ ) {
			count += previous[i].vertices.Num();
		}
		for ( int i = 0; i < current.Num(); i++ ) {
			count += current[i].vertices.Num();
		}
		return count;
	}

	// Results are queried only after all appearances have been recorded: a later
	// duplicate invalidates the first appearance as well as every subsequent one.
	int Record( const ptMotionKey_t &key, const ptVertex_t *verts, int numVerts,
				const int *indexes, int numIndexes ) {
		if ( !key.entityGeneration || !key.model || !key.geometry || !key.material ) {
			return -1;
		}
		const int hashKey = Hash( key );
		for ( int i = currentHash.First( hashKey ); i >= 0; i = currentHash.Next( i ) ) {
			if ( current[i].key == key ) {
				current[i].duplicate	 = true;
				current[i].surfaceId	 = 0;
				current[i].previousIndex = -1;
				return i;
			}
		}
		if ( !verts || !indexes || numVerts <= 0 || numIndexes < 3 || numIndexes % 3 != 0 ) {
			return -1;
		}
		for ( int i = 0; i < numIndexes; i++ ) {
			if ( indexes[i] < 0 || indexes[i] >= numVerts ) {
				return -1;
			}
		}

		const int slot = current.Num();
		if ( slot == current.NumAllocated() ) {
			current.Resize( current.NumAllocated() > 0 ? current.NumAllocated() * 2 : 16 );
		}
		current.SetNum( slot + 1, false );
		snapshot_t &snapshot   = current[slot];
		snapshot.key		   = key;
		snapshot.surfaceId	   = 0;
		snapshot.previousIndex = -1;
		snapshot.duplicate	   = false;
		snapshot.vertices.SetNum( numVerts );
		snapshot.indexes.SetNum( numIndexes );
		memcpy( snapshot.indexes.Ptr(), indexes, numIndexes * sizeof( int ) );
		for ( int i = 0; i < numVerts; i++ ) {
			memcpy( snapshot.vertices[i].position, verts[i].position, sizeof( verts[i].position ) );
			memcpy( snapshot.vertices[i].normal, verts[i].normal, sizeof( verts[i].normal ) );
			memcpy( snapshot.vertices[i].texcoord, verts[i].texcoord, sizeof( verts[i].texcoord ) );
		}
		for ( int i = previousHash.First( hashKey ); i >= 0; i = previousHash.Next( i ) ) {
			const snapshot_t &old = previous[i];
			if ( old.key == key && !old.duplicate && old.surfaceId && SameLayout( old, snapshot ) ) {
				snapshot.surfaceId	   = old.surfaceId;
				snapshot.previousIndex = i;
				break;
			}
		}
		if ( !snapshot.surfaceId && nextSurfaceId ) {
			snapshot.surfaceId = nextSurfaceId++;
		}
		currentHash.Add( hashKey, slot );
		return slot;
	}

	unsigned int SurfaceId( int slot ) const {
		return nextSurfaceId && slot >= 0 && slot < current.Num() ? current[slot].surfaceId : 0;
	}

	bool IsDuplicate( int slot ) const {
		return slot >= 0 && slot < current.Num() && current[slot].duplicate;
	}

	bool ApplyPrevious( int slot, ptVertex_t *verts, int numVerts ) const {
		if ( !SurfaceId( slot ) || current[slot].previousIndex < 0 ) {
			return false;
		}
		const snapshot_t &old = previous[current[slot].previousIndex];
		if ( old.vertices.Num() != numVerts ) {
			return false;
		}
		for ( int i = 0; i < numVerts; i++ ) {
			memcpy( verts[i].previousPosition, old.vertices[i].position, sizeof( verts[i].previousPosition ) );
			memcpy( verts[i].previousNormal, old.vertices[i].normal, sizeof( verts[i].previousNormal ) );
		}
		return true;
	}

private:
	struct vertex_t {
		float position[3];
		float normal[3];
		float texcoord[2];
	};

	struct snapshot_t {
		ptMotionKey_t	 key;
		idList<vertex_t> vertices;
		idList<int>		 indexes;
		unsigned int	 surfaceId;
		int				 previousIndex;
		bool			 duplicate;
	};

	static int Hash( const ptMotionKey_t &key ) {
		return (int)( key.entityGeneration ^ (unsigned int)(uintptr_t)key.geometry );
	}

	static bool SameLayout( const snapshot_t &a, const snapshot_t &b ) {
		if ( a.vertices.Num() != b.vertices.Num() || a.indexes.Num() != b.indexes.Num()
			 || memcmp( a.indexes.Ptr(), b.indexes.Ptr(), a.indexes.Num() * sizeof( int ) ) != 0 ) {
			return false;
		}
		for ( int i = 0; i < a.vertices.Num(); i++ ) {
			if ( memcmp( a.vertices[i].texcoord, b.vertices[i].texcoord, sizeof( a.vertices[i].texcoord ) ) != 0 ) {
				return false;
			}
		}
		return true;
	}

	idList<snapshot_t> previous;
	idList<snapshot_t> current;
	idHashIndex		   previousHash;
	idHashIndex		   currentHash;
	unsigned int	   nextSurfaceId;
};

#endif /* !__PT_MOTION_CACHE_H__ */
