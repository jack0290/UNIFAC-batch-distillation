#ifndef UNIFAC_H
#define UNIFAC_H
#include "main.h"
#include "list.h"

typedef struct {
	INT mainGroup;		// main group this belongs to
	FLOAT R_k, Q_k;		// relative volume and surface area
} SubgroupData;

typedef struct {
	SubgroupData* data;	// inside SubgroupsInternal
	INT v_k;			// number of times this subgroup appears in this component
} FilePart;

typedef struct {
	SubgroupData data;	// copy, not a pointer
	INT v_k;			// 
} ComponentPart;

typedef struct {
	PWCHAR str;
	UINT allocSize;		// allocated size is (len+1) * sizeof( WCHAR)
} RenderName;

typedef struct {
	RenderName* sg1, *sg2;	// sub group names
	INT mg1, mg2;			// main group indexes
} MissingInteraction;

#define MAX_MISSING_INTERACTIONS	( 8 )		// visualise this many missing interactions
#define IS_COMPONENT_WATER( IndexedComponentPtr ) ( fabsf( IndexedComponentPtr->MW - 18.01468f ) < 0.01f )

typedef struct {

	INT input_weight;	// (false sharing here)
	FLOAT MW;
	FLOAT A,B,C;	// antoine, with optional extension terms below
	FLOAT D_x_lnT;	//	D*ln(T)
	FLOAT E_x_TF;	//	E*T^F
	FLOAT F;		//	for the term above
	FLOAT G_x_TH;	//	G*T^H
	FLOAT H;		//	as with F
	BOOL hasExt;	//
	// all terms are converted for T in K, p in kPa, and log in base e
	// unless stated otherwise, these are always the units being worked with

	FLOAT r,q;					// sum of v_k * R_k of all parts
	List file_parts;			// FilePart
	RenderName name;			// on the heap

	struct CachedBP* uit_bp;	// UI thread
	struct CachedBP* simt_bp;	// simulation thread
} IndexedComponent;

typedef struct CachedBP {
	FLOAT P, bpDegC_Or_K;		// user defines the boiling point units
	FLOAT polarity;				// K/(g/mol)
	
	// the polarity value of water is 20
	// for organics, it ranges between 3 (chlorinated solvents) to 10 (methanol)

} CachedBP;

typedef struct {
	INT v_k;
} SimulatedPart;

typedef struct {
	IndexedComponent* data;
	SimulatedPart* simulated_parts;
	FLOAT mols, bulk_x_i, backupMols;	
	FLOAT y_i;			// temporary, used for storing predicted vapour composition
} SimulatedComponent;

#define SIMULATION_PENDING_SHUTDOWN ( UINT_MAX )

typedef enum {
	MODEL_IDEAL = 0,
	MODEL_UNIFAC,
	MODEL_COUNT
} ThermoModel;

typedef enum {
	COMPUTE_UNIFAC_SIMULATION	= ( 1<<0 ),
	COMPUTE_IDEAL_SIMULATION	= ( 1<<1 ),

	COMPUTE_UNIFAC_VLE			= ( 1<<2 ),
	COMPUTE_IDEAL_VLE			= ( 1<<3 ),

	COMPUTE_NONE				= 0,
	COMPUTE_ALL					= UINT_MAX
} RequestedComputation;

/// threaded values
typedef struct {
	BYTE		pad0[ cacheline ];
	SRWLOCK		ReqSimulationLock;
	UINT		ReqSimulation;				// counter, increments when simulation changes requiring recomputation
	FLOAT		ReqSimP;					// pressure of simulation
	INT			ReqCOI;						// computed component of interest (not the selected one, which the ui handles)
	UINT		ReqPlates;					// number of ideal stages
	RequestedComputation ReqCompute;		// can be changed without incrementing ReqSimulation
	INT			ReqBalanceComponent;
	BOOL		ReqVLLE, ReqDryOrganics, ReqPureWater;

	HANDLE		hSimulationEvent;
	HANDLE		hSimulationThread;

	BYTE		pad1[ cacheline ];			// Indexed itself and contents are largely read only
	List		Indexed;					// IndexedComponent; only input_weight is under the lock 
} InsulatedGlobalSimData;

extern InsulatedGlobalSimData gSim;

extern VOID UNIFAC_Entry( );
extern BOOL UNIFAC_Create( );
extern VOID UNIFAC_Shutdown( );

#define LnPNotComputed	( FLT_MAX )
#define InDegC			( TRUE )
#define InDegK			( FALSE )

extern BOOL UNIFAC_LaunchSimulationThread( );
extern VOID UNIFAC_CacheComponentBP( IndexedComponent* i, CachedBP* bp, FLOAT P, FLOAT* lnP, BOOL degC );
extern VOID UNIFAC_UpdateReqCOILocked( INT rawSelectedCOI );				// must be called with ReqSimulationLock acquired for write
extern VOID UNIFAC_CanUseVLLEOptions( BOOL* poutHasOrganics, BOOL* poutHasWater );	// lock not needed
#endif